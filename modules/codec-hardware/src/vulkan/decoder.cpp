// H.265 read by the card. What a sequence says of itself is read here, and which pictures each refers to is kept here; the card does
// the rest.
module;
#include <vulkan/vulkan_core.h>
module openhal.codec.vulkan;

import std;
import openhal.codec.hevc;
import openhal.codec.shaders;
import openhal.codec.units;

namespace openhal::codec {

namespace {

using namespace card;

constexpr std::uint32_t kUnderWay = 4;
constexpr std::uint8_t  kNone = 0xff;

constexpr std::uint32_t up(std::uint32_t v, std::uint32_t to) { return (v + to - 1) / to * to; }

class Decoder final : public InTurn {
public:
    Decoder(Cards card, std::unique_ptr<Profile> profile, const Open& as, Answers answers)
        : InTurn{std::move(answers)}, card_{std::move(card)}, queue_{card_->next(card_->decodes)}, profile_{std::move(profile)}, as_{as}, mapped_{card_},
          halved_{as.kind == kind::halved || as.kind == kind::deep}, deep_{as.kind == kind::deep || as.kind == kind::deep_full},
          together_{(profile_->decoder.flags & VK_VIDEO_DECODE_CAPABILITY_DPB_AND_OUTPUT_COINCIDE_BIT_KHR) != 0}, change_{card_, shaders::pixels, halved_, deep_}, reads_{line(card_)}, shows_{line(card_)} {
        for (auto& s : steps_) s.reads = {card_, queue_.family}, s.shows = {card_, card_->computes->family};
        answers_ = std::jthread{[this](std::stop_token) { tells(); }};
        begin();
    }
    ~Decoder() override {
        end();
        {
            const std::scoped_lock held{mutex_};
            leaves_ = true;
        }
        changed_.notify_all();
        answers_.join();
    }

protected:
    void one(Picture picture) override {
        settle(kUnderWay - 1);
        const auto number = picture.number;
        bool       whole  = false;
        const auto no = [&](std::string why) {
            broken_ = true;
            settle(0);                             // what was under way is answered first
            answer({.number = number, .whole = whole, .reason = std::move(why)});
        };
        std::vector<std::span<const std::byte>> slices;
        for (const auto& unit : units_of(picture.bytes, true)) {
            if (unit.is == Unit::whole || unit.is == Unit::part) slices.push_back(unit.bytes), whole |= unit.is == Unit::whole;
            else if (unit.is != Unit::other)
                if (const auto known = learns(unit); !known) return no(known.error());
        }
        if (slices.empty()) return no("the bytes hold no picture");
        if (broken_ && !whole) return no("a picture before it is missing");
        const auto first = hevc::slice(slices.front(), known_);
        if (!first) return no(first.error());
        if (!first->first) return no("its first slice is missing");
        try {
            const auto& pictures = known_.pictures.at(first->pictures)->set;
            const auto& sequence = *known_.sequences.at(pictures.pps_seq_parameter_set_id);
            if (const auto fits = begins(sequence, whole); !fits) return no(fits.error());
            const auto refers = finds(sequence, *first);
            if (!refers) return no(refers.error());
            auto& step = steps_[count_ % kUnderWay];
            reads(step, slices, pictures, *first, *refers);
            shows(step, sequence, picture, refers->own);
            broken_ = false;
            step.given = std::move(picture), step.whole = whole;
            {
                const std::scoped_lock held{mutex_};
                ++count_;
            }
            changed_.notify_all();
        } catch (const Failed& failed) {
            no(failed.what());
        }
    }

private:
    struct Step {
        Commands reads, shows;
        Buffer   bits, planes, copied;
        Image    picture;                          // where the card does not show a picture from where it keeps it
        Picture  given;
        bool     whole { false };
        std::uint64_t comes { 0 };                 // on `shows_`, and then it is there
    };
    struct Slot { std::int32_t order; bool far; };
    struct Refers { std::uint32_t own; std::int32_t order; std::vector<std::uint8_t> before, after, far; };

    // Waits until at most so many are under way.
    void settle(std::uint64_t most) {
        std::unique_lock held{mutex_};
        changed_.wait(held, [&] { return count_ - told_ <= most; });
    }

    std::expected<void, std::string> learns(const Written& unit) {
        const auto keep = [&](auto& all, auto read, std::uint8_t number) {
            auto& there = all[number];
            there = std::move(read);
            settle(0);
            parameters_ = {};
        };
        // The same again, as it stands before every whole picture, is nothing new.
        auto& last = said_[static_cast<std::size_t>(unit.is)];
        if (unit.is != Unit::picture_parameters && parameters_ && std::ranges::equal(last, unit.bytes)) return {};
        if (unit.is == Unit::picture_parameters && parameters_ && std::ranges::equal(last, unit.bytes) && known_.pictures.size() == 1) return {};
        last.assign(unit.bytes.begin(), unit.bytes.end());
        if (unit.is == Unit::video_parameters) {
            auto read = hevc::video(unit.bytes);
            if (!read) return std::unexpected(read.error());
            const auto number = (*read)->set.vps_video_parameter_set_id;
            keep(known_.videos, *std::move(read), number);
        } else if (unit.is == Unit::sequence_parameters) {
            auto read = hevc::sequence(unit.bytes);
            if (!read) return std::unexpected(read.error());
            const auto number = (*read)->set.sps_seq_parameter_set_id;
            std::erase_if(known_.pictures, [&](const auto& p) { return p.second->set.pps_seq_parameter_set_id == number; });    // they spoke of the one before
            keep(known_.sequences, *std::move(read), number);
        } else {
            auto read = hevc::pictures(unit.bytes, known_);
            if (!read) return std::unexpected(read.error());
            const auto number = (*read)->set.pps_pic_parameter_set_id;
            keep(known_.pictures, *std::move(read), number);
        }
        return {};
    }

    // That the sequence is what was asked for, and a session and room for it.
    std::expected<void, std::string> begins(const hevc::Sequence& s, bool whole) {
        const auto& set = s.set;
        if (s.width != as_.width || s.height != as_.height) return std::unexpected(std::format("the picture is {} by {}", s.width, s.height));
        if (set.chroma_format_idc != (halved_ ? STD_VIDEO_H265_CHROMA_FORMAT_IDC_420 : STD_VIDEO_H265_CHROMA_FORMAT_IDC_444) || set.bit_depth_luma_minus8 != (deep_ ? 2 : 0) || set.bit_depth_chroma_minus8 != set.bit_depth_luma_minus8)
            return std::unexpected("the picture is of another kind");
        const VkExtent2D size{set.pic_width_in_luma_samples, set.pic_height_in_luma_samples};
        const auto slots = std::min<std::uint32_t>(set.pDecPicBufMgr->max_dec_pic_buffering_minus1[set.sps_max_sub_layers_minus1] + 2u, profile_->can.maxDpbSlots);
        if (size.width > profile_->can.maxCodedExtent.width || size.height > profile_->can.maxCodedExtent.height || size.width < profile_->can.minCodedExtent.width || size.height < profile_->can.minCodedExtent.height)
            return std::unexpected("the card decodes no picture of this size");
        if (!session_ || size.width != coded_.width || size.height != coded_.height || slots > slots_.size()) {
            if (!whole) return std::unexpected("a picture before it is missing");
            settle(0);
            coded_ = size, parameters_ = {}, session_ = {}, session_memory_.clear(), slots_.assign(slots, std::nullopt), begun_ = false;
            const VkVideoSessionCreateInfoKHR how{.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_CREATE_INFO_KHR, .queueFamilyIndex = queue_.family, .pVideoProfile = &profile_->profile, .pictureFormat = profile_->format,
                                                  .maxCodedExtent = coded_, .referencePictureFormat = profile_->format, .maxDpbSlots = slots, .maxActiveReferencePictures = std::min(slots - 1, profile_->can.maxActiveReferencePictures),
                                                  .pStdHeaderVersion = &profile_->can.stdHeaderVersion};
            session_ = card::session(card_, how, session_memory_);
            const auto grain = profile_->can.pictureAccessGranularity;
            const VkExtent2D room{up(coded_.width, std::max(grain.width, 2u)), up(coded_.height, std::max(grain.height, 2u))};
            laid_ = {room.width, room.height, halved_, deep_};
            const std::array families{card_->computes->family, queue_.family};
            constexpr VkImageUsageFlags kShown = VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
            kept_ = image(card_, profile_->format, room, slots, VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR | (together_ ? kShown : 0), &profile_->list, together_ ? std::span{families} : std::span{families}.last(1));
            for (auto& step : steps_) {
                step.planes = buffer(card_, laid_.bytes(), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, Lies::card);
                if (!together_) step.picture = image(card_, profile_->format, room, 1, kShown, &profile_->list, families);
            }
        }
        if (parameters_) return {};
        settle(0);
        std::vector<StdVideoH265VideoParameterSet>    videos;
        std::vector<StdVideoH265SequenceParameterSet> sequences;
        std::vector<StdVideoH265PictureParameterSet>  pictures;
        for (const auto& [n, v] : known_.videos) videos.push_back(v->set);
        for (const auto& [n, q] : known_.sequences) sequences.push_back(q->set);
        for (const auto& [n, p] : known_.pictures) pictures.push_back(p->set);
        const auto count = [](const auto& v) { return static_cast<std::uint32_t>(v.size()); };
        const VkVideoDecodeH265SessionParametersAddInfoKHR sets{.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_SESSION_PARAMETERS_ADD_INFO_KHR, .stdVPSCount = count(videos), .pStdVPSs = videos.data(),
                                                                .stdSPSCount = count(sequences), .pStdSPSs = sequences.data(), .stdPPSCount = count(pictures), .pStdPPSs = pictures.data()};
        const VkVideoDecodeH265SessionParametersCreateInfoKHR newer{.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_SESSION_PARAMETERS_CREATE_INFO_KHR, .maxStdVPSCount = count(videos), .maxStdSPSCount = count(sequences),
                                                                    .maxStdPPSCount = count(pictures), .pParametersAddInfo = &sets};
        const VkVideoSessionParametersCreateInfoKHR how{.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_CREATE_INFO_KHR, .pNext = &newer, .videoSession = session_.get()};
        VkVideoSessionParametersKHR it;
        check(card_->vk.vkCreateVideoSessionParametersKHR(card_->device, &how, nullptr, &it), "the card takes no such sequence");
        parameters_ = {card_, it, [](const Card& c, VkVideoSessionParametersKHR one) { c.vk.vkDestroyVideoSessionParametersKHR(c.device, one, nullptr); }};
        return {};
    }

    // Its place in the order, and the pictures it refers to among those that are kept; what it does not name is kept no longer (8.3.1, 8.3.2).
    std::expected<Refers, std::string> finds(const hevc::Sequence& s, const hevc::Slice& slice) {
        const auto wraps = std::int32_t{1} << (s.set.log2_max_pic_order_cnt_lsb_minus4 + 4);
        const auto low   = static_cast<std::int32_t>(slice.low);
        Refers out{};
        if (slice.idr || (slice.whole && (broken_ || slice.unit < 19))) out.order = slice.idr ? 0 : low;
        else {
            const auto last = anchor_ & (wraps - 1), high = anchor_ - last;
            out.order = low + (low < last && last - low >= wraps / 2 ? high + wraps : low > last && low - last > wraps / 2 ? high - wraps : high);
        }
        std::vector<bool> named(slots_.size(), false);
        const auto find = [&](auto&& is) -> std::optional<std::uint8_t> {
            for (std::size_t i = 0; i < slots_.size(); ++i) if (slots_[i] && is(*slots_[i])) return named[i] = true, static_cast<std::uint8_t>(i);
            return std::nullopt;
        };
        bool missing = false;
        if (!slice.idr) {
            for (const auto& far : slice.far) {
                const auto there = far.cycle ? find([&](const Slot& k) { return k.order == out.order - static_cast<std::int32_t>(*far.cycle) * wraps - (out.order & (wraps - 1)) + static_cast<std::int32_t>(far.low); })
                                             : find([&](const Slot& k) { return (k.order & (wraps - 1)) == static_cast<std::int32_t>(far.low); });
                if (there) slots_[*there]->far = true;
                if (far.used) there ? out.far.push_back(*there) : void(missing = true);
            }
            for (const auto& near : slice.set.near) {
                const auto there = find([&](const Slot& k) { return !k.far && k.order == out.order + near.delta; });
                if (near.used) there ? (near.delta < 0 ? out.before : out.after).push_back(*there) : void(missing = true);
            }
        }
        if (out.before.size() > 8 || out.after.size() > 8 || out.far.size() > 8) return std::unexpected("it refers to too many pictures");
        for (std::size_t i = 0; i < slots_.size(); ++i) if (!named[i] || slice.idr) slots_[i].reset();
        if (missing) return std::unexpected("a picture before it is missing");
        const auto free = std::ranges::find_if(slots_, [](const auto& k) { return !k; });
        if (free == slots_.end()) return std::unexpected("it keeps more pictures than it said");
        out.own = static_cast<std::uint32_t>(free - slots_.begin());
        // Those that may be left out are nobody's anchor (8.3.1).
        if (const bool aside = (slice.unit >= 6 && slice.unit <= 9) || (slice.unit <= 14 && slice.unit % 2 == 0); !aside) anchor_ = out.order;
        return out;
    }

    void reads(Step& step, std::span<const std::span<const std::byte>> slices, const StdVideoH265PictureParameterSet& pictures, const hevc::Slice& first, const Refers& refers) {
        const auto align = std::max<VkDeviceSize>(profile_->can.minBitstreamBufferSizeAlignment, 1);
        VkDeviceSize size = 0;
        for (const auto& s : slices) size += 3 + s.size();
        size = (size + align - 1) / align * align;
        if (step.bits.bytes.size() < size) step.bits = buffer(card_, std::max<VkDeviceSize>(size * 3 / 2 / align * align + align, align * 1024), VK_BUFFER_USAGE_VIDEO_DECODE_SRC_BIT_KHR, Lies::here, &profile_->list);
        std::vector<std::uint32_t> begin;
        constexpr std::array kCode{std::byte{0}, std::byte{0}, std::byte{1}};
        std::size_t at = 0;
        for (const auto& s : slices) {
            begin.push_back(static_cast<std::uint32_t>(at));
            std::ranges::copy(kCode, step.bits.bytes.begin() + static_cast<std::ptrdiff_t>(at));
            std::ranges::copy(s, step.bits.bytes.begin() + static_cast<std::ptrdiff_t>(at + kCode.size()));
            at += kCode.size() + s.size();
        }
        std::ranges::fill(step.bits.bytes.subspan(at, static_cast<std::size_t>(size) - at), std::byte{0});

        std::vector<VkVideoPictureResourceInfoKHR>      lie(slots_.size());
        std::vector<StdVideoDecodeH265ReferenceInfo>    said(slots_.size());
        std::vector<VkVideoDecodeH265DpbSlotInfoKHR>    newer(slots_.size());
        const auto slot = [&](std::uint32_t i, std::int32_t order, bool far) {
            lie[i]  = {.sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR, .codedExtent = coded_, .imageViewBinding = kept_.views[i].get()};
            said[i] = {.flags = {.used_for_long_term_reference = far}, .PicOrderCntVal = order};
            newer[i] = {.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_DPB_SLOT_INFO_KHR, .pStdReferenceInfo = &said[i]};
            return VkVideoReferenceSlotInfoKHR{.sType = VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR, .pNext = &newer[i], .slotIndex = static_cast<std::int32_t>(i), .pPictureResource = &lie[i]};
        };
        std::vector<VkVideoReferenceSlotInfoKHR> bound, used;
        for (std::uint32_t i = 0; i < slots_.size(); ++i) {
            if (!slots_[i]) continue;
            bound.push_back(slot(i, slots_[i]->order, slots_[i]->far));
            for (const auto* const list : {&refers.before, &refers.after, &refers.far}) if (std::ranges::contains(*list, i)) { used.push_back(bound.back()); break; }
        }
        const auto own = slot(refers.own, refers.order, false);
        bound.push_back(own);
        bound.back().slotIndex = -1;

        const auto into = step.reads.begin();
        constexpr auto kReads = VK_PIPELINE_STAGE_2_VIDEO_DECODE_BIT_KHR;
        constexpr auto kBoth  = VK_ACCESS_2_VIDEO_DECODE_READ_BIT_KHR | VK_ACCESS_2_VIDEO_DECODE_WRITE_BIT_KHR;
        if (begun_) written(*card_, into, kReads, VK_ACCESS_2_VIDEO_DECODE_WRITE_BIT_KHR, kReads, kBoth);
        else turn(*card_, into, kept_.image.get(), 0, static_cast<std::uint32_t>(slots_.size()), {VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_VIDEO_DECODE_DPB_KHR, VK_PIPELINE_STAGE_2_NONE, 0, kReads, kBoth});
        if (!together_) turn(*card_, into, step.picture.image.get(), 0, 1, {VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_VIDEO_DECODE_DST_KHR, VK_PIPELINE_STAGE_2_NONE, 0, kReads, VK_ACCESS_2_VIDEO_DECODE_WRITE_BIT_KHR});
        const VkVideoBeginCodingInfoKHR begins{.sType = VK_STRUCTURE_TYPE_VIDEO_BEGIN_CODING_INFO_KHR, .videoSession = session_.get(), .videoSessionParameters = parameters_.get(),
                                               .referenceSlotCount = static_cast<std::uint32_t>(bound.size()), .pReferenceSlots = bound.data()};
        card_->vk.vkCmdBeginVideoCodingKHR(into, &begins);
        if (!begun_) {
            const VkVideoCodingControlInfoKHR control{.sType = VK_STRUCTURE_TYPE_VIDEO_CODING_CONTROL_INFO_KHR, .flags = VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR};
            card_->vk.vkCmdControlVideoCodingKHR(into, &control);
            begun_ = true;
        }
        StdVideoDecodeH265PictureInfo about{};
        about.flags.IrapPicFlag = first.whole, about.flags.IdrPicFlag = first.idr, about.flags.IsReference = 1, about.flags.short_term_ref_pic_set_sps_flag = first.listed;
        about.sps_video_parameter_set_id = pictures.sps_video_parameter_set_id, about.pps_seq_parameter_set_id = pictures.pps_seq_parameter_set_id, about.pps_pic_parameter_set_id = pictures.pps_pic_parameter_set_id;
        about.NumDeltaPocsOfRefRpsIdx = first.predicted, about.NumBitsForSTRefPicSetInSlice = first.bits, about.PicOrderCntVal = refers.order;
        const auto list = [](auto& into_, const std::vector<std::uint8_t>& from) { std::ranges::fill(into_, kNone), std::ranges::copy(from, into_); };
        list(about.RefPicSetStCurrBefore, refers.before), list(about.RefPicSetStCurrAfter, refers.after), list(about.RefPicSetLtCurr, refers.far);
        const VkVideoDecodeH265PictureInfoKHR newest{.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_PICTURE_INFO_KHR, .pStdPictureInfo = &about, .sliceSegmentCount = static_cast<std::uint32_t>(begin.size()), .pSliceSegmentOffsets = begin.data()};
        VkVideoDecodeInfoKHR decode{.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_INFO_KHR, .pNext = &newest, .srcBuffer = step.bits.buffer.get(), .srcBufferRange = size, .dstPictureResource = *own.pPictureResource,
                                    .pSetupReferenceSlot = &own, .referenceSlotCount = static_cast<std::uint32_t>(used.size()), .pReferenceSlots = used.data()};
        if (!together_) decode.dstPictureResource.imageViewBinding = step.picture.views[0].get();
        card_->vk.vkCmdDecodeVideoKHR(into, &decode);
        const VkVideoEndCodingInfoKHR ends{.sType = VK_STRUCTURE_TYPE_VIDEO_END_CODING_INFO_KHR};
        card_->vk.vkCmdEndVideoCodingKHR(into, &ends);
        // What is shown from where it is kept is read there first, by another queue.
        card_->submit(queue_, step.reads.end(), {{shows_.get(), together_ ? shown_ : 0, kReads}}, {reads_.get(), ++read_});
        slots_[refers.own] = Slot{refers.order, false};
    }

    void shows(Step& step, const hevc::Sequence& s, const Picture& picture, std::uint32_t own) {
        const auto into  = step.shows.begin();
        const auto image = together_ ? kept_.image.get() : step.picture.image.get();
        const auto layer = together_ ? own : 0;
        const auto stays = together_ ? VK_IMAGE_LAYOUT_VIDEO_DECODE_DPB_KHR : VK_IMAGE_LAYOUT_VIDEO_DECODE_DST_KHR;
        turn(*card_, into, image, layer, 1, {stays, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT});
        const auto copies = laid_.copies(layer);
        card_->vk.vkCmdCopyImageToBuffer(into, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, step.planes.buffer.get(), 2, copies.data());
        if (together_) turn(*card_, into, image, layer, 1, {VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, stays, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_2_NONE, 0});
        written(*card_, into, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
        auto to = mapped_.at(picture.pixels, picture.holds);
        if (to) step.copied = {};
        else {
            if (step.copied.bytes.size() < picture.pixels.size()) step.copied = buffer(card_, picture.pixels.size(), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Lies::read_here);
            to = Mapped::At{step.copied.buffer.get(), 0};
        }
        const auto [red, blue] = s.matrix == 5 || s.matrix == 6 ? std::pair{0.299f, 0.114f} : s.matrix == 9 || s.matrix == 10 ? std::pair{0.2627f, 0.0593f} : std::pair{0.2126f, 0.0722f};
        const std::array numbers{as_.width, as_.height, to->word, picture.stride / 4, laid_.words(laid_.light_stride()), laid_.colours_at(), laid_.colours_stride(), s.wide ? 1u : 0u,
                                 std::bit_cast<std::uint32_t>(red), std::bit_cast<std::uint32_t>(blue)};
        change_.record(into, step.planes.buffer.get(), to->buffer, numbers, (as_.width + 15) / 16, (as_.height + 15) / 16);
        written(*card_, into, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
        card_->submit(*card_->computes, step.shows.end(), {{reads_.get(), read_}}, {shows_.get(), ++shown_});
        step.comes = shown_;
    }

    void tells() {
        while (true) {
            {
                std::unique_lock held{mutex_};
                changed_.wait(held, [&] { return count_ != told_ || leaves_; });
                if (count_ == told_) return;
            }
            auto&      step  = steps_[told_ % kUnderWay];
            const auto given = std::move(step.given);
            Answer     out{.number = given.number, .whole = step.whole};
            if (!comes(*card_, shows_.get(), step.comes)) out.reason = "the card does not come to an end", broken_ = true;
            else if (!step.copied.bytes.empty()) std::ranges::copy(step.copied.bytes.first(given.pixels.size()), given.pixels.begin());
            answer(std::move(out));
            {
                const std::scoped_lock held{mutex_};
                ++told_;
            }
            changed_.notify_all();
        }
    }

    Cards                                 card_;
    Queue&                                queue_;
    std::unique_ptr<Profile>              profile_;
    Open                                  as_;
    Mapped                                mapped_;
    bool                                  halved_, deep_;
    bool                                  together_;                // a picture is shown from where it is kept
    Change                                change_;
    Made<VkSemaphore>                     reads_, shows_;
    std::uint64_t                         read_ { 0 }, shown_ { 0 };
    hevc::Known                           known_;
    std::array<std::vector<std::byte>, 3> said_;
    VkExtent2D                            coded_ {};
    Laid                                  laid_ {};
    std::vector<Made<VkDeviceMemory>>     session_memory_;
    Made<VkVideoSessionKHR>               session_;
    Made<VkVideoSessionParametersKHR>     parameters_;
    Image                                 kept_;
    std::vector<std::optional<Slot>>      slots_;
    std::int32_t                          anchor_ { 0 };            // the place of the last that others count from
    bool                                  begun_ { false };
    std::atomic<bool>                     broken_ { true };
    std::array<Step, kUnderWay>           steps_;
    std::mutex                            mutex_;
    std::condition_variable               changed_;
    std::uint64_t                         count_ { 0 }, told_ { 0 };
    bool                                  leaves_ { false };
    std::jthread                          answers_;
};

}  // namespace

std::unique_ptr<Coder> decoder(Cards card, std::unique_ptr<Profile> profile, const Open& as, Answers answers) { return std::make_unique<Decoder>(std::move(card), std::move(profile), as, std::move(answers)); }

}  // namespace openhal::codec
