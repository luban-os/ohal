// H.265 made by the card. Each picture refers to one before it, and the last few are kept, so that a receiver that lost some is given
// one that refers to what it has.
module;
#include <vulkan/vulkan_core.h>
module openhal.codec.vulkan;

import std;
import openhal.codec.shaders;

namespace openhal::codec {

namespace {

using namespace card;

constexpr std::uint32_t kKept = 4, kSlots = kKept + 1, kUnderWay = 4;

constexpr auto held = [](const auto& slot) { return slot.has_value(); };
constexpr std::uint32_t up(std::uint32_t v, std::uint32_t to) { return (v + to - 1) / to * to; }

struct Level { StdVideoH265LevelIdc level; std::uint64_t picture, second, bits; };    // the most light samples of each, and bits in its main tier
constexpr std::array kLevels{Level{STD_VIDEO_H265_LEVEL_IDC_4_1, 2'228'224, 133'693'440, 20'000'000}, Level{STD_VIDEO_H265_LEVEL_IDC_5_0, 8'912'896, 267'386'880, 25'000'000},
                             Level{STD_VIDEO_H265_LEVEL_IDC_5_1, 8'912'896, 534'773'760, 40'000'000}, Level{STD_VIDEO_H265_LEVEL_IDC_5_2, 8'912'896, 1'069'547'520, 60'000'000},
                             Level{STD_VIDEO_H265_LEVEL_IDC_6_0, 35'651'584, 1'069'547'520, 60'000'000}, Level{STD_VIDEO_H265_LEVEL_IDC_6_1, 35'651'584, 2'139'095'040, 120'000'000},
                             Level{STD_VIDEO_H265_LEVEL_IDC_6_2, 1ull << 60, 1ull << 60, 240'000'000}};

class Encoder final : public InTurn {
public:
    Encoder(Cards card, std::unique_ptr<Profile> profile, const Open& as, Answers answers)
        : InTurn{std::move(answers)}, card_{std::move(card)}, queue_{card_->next(card_->encodes)}, profile_{std::move(profile)}, as_{as}, mapped_{card_} {
        const bool deep = as.kind == kind::deep || as.kind == kind::deep_full, halved = as.kind == kind::halved || as.kind == kind::deep;
        coded_ = {up(as.width, 8), up(as.height, 8)};
        const auto  grain = profile_->encoder.encodeInputPictureGranularity, apart = profile_->can.pictureAccessGranularity;
        const VkExtent2D size{up(up(coded_.width, std::max(grain.width, 1u)), 64), up(up(coded_.height, std::max(grain.height, 1u)), 32)};
        laid_ = {size.width, size.height, halved, deep};
        change_.emplace(card_, shaders::planes, halved, deep);
        makes_ = line(card_), codes_ = line(card_);

        const VkVideoSessionCreateInfoKHR how{.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_CREATE_INFO_KHR, .queueFamilyIndex = queue_.family, .pVideoProfile = &profile_->profile, .pictureFormat = profile_->format,
                                              .maxCodedExtent = coded_, .referencePictureFormat = profile_->format, .maxDpbSlots = kSlots, .maxActiveReferencePictures = 1, .pStdHeaderVersion = &profile_->can.stdHeaderVersion};
        session_ = card::session(card_, how, session_memory_);
        parameters();
        const std::array own{queue_.family};
        kept_ = image(card_, profile_->format, {up(coded_.width, apart.width), up(coded_.height, apart.height)}, kSlots, VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR, &profile_->list, own);

        const VkQueryPoolVideoEncodeFeedbackCreateInfoKHR told{.sType = VK_STRUCTURE_TYPE_QUERY_POOL_VIDEO_ENCODE_FEEDBACK_CREATE_INFO_KHR, .pNext = &profile_->profile,
                                                               .encodeFeedbackFlags = VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BUFFER_OFFSET_BIT_KHR | VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BYTES_WRITTEN_BIT_KHR};
        const VkQueryPoolCreateInfo queries{.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .pNext = &told, .queryType = VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR, .queryCount = kUnderWay};
        VkQueryPool pool;
        check(card_->vk.vkCreateQueryPool(card_->device, &queries, nullptr, &pool), "the card does not say how long a picture became");
        queries_ = {card_, pool, [](const Card& c, VkQueryPool it) { c.vk.vkDestroyQueryPool(c.device, it, nullptr); }};
        const std::array families{card_->computes->family, queue_.family};
        const auto room = up(std::max(as.width * as.height * 3 / 2, 1u << 20), static_cast<std::uint32_t>(profile_->can.minBitstreamBufferSizeAlignment));
        for (auto& s : steps_) {
            s.makes   = {card_, card_->computes->family};
            s.codes   = {card_, queue_.family};
            s.planes  = buffer(card_, laid_.bytes(), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, Lies::card);
            s.picture = image(card_, profile_->format, size, 1, VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR | VK_IMAGE_USAGE_TRANSFER_DST_BIT, &profile_->list, families);
            s.bits    = buffer(card_, room, VK_BUFFER_USAGE_VIDEO_ENCODE_DST_BIT_KHR, Lies::read_here, &profile_->list);
        }
        rate_ = as.pace, bends_ = true;
        answers_ = std::jthread{[this](std::stop_token over) { tells(over); }};
        begin();
    }
    ~Encoder() override {
        end();
        {
            const std::scoped_lock held{mutex_};
            leaves_ = true;
        }
        changed_.notify_all();
        answers_.join();                           // once all that is under way was answered
    }

protected:
    void one(Picture picture) override {
        auto& step = steps_[count_ % kUnderWay];
        {
            std::unique_lock held{mutex_};
            changed_.wait(held, [&] { return count_ - told_ < kUnderWay; });
        }
        const auto number = picture.number;
        try {
            const auto n = count_ + 1;
            makes(step, picture);
            codes(step, picture, n);
            step.given = std::move(picture);
            {
                const std::scoped_lock held{mutex_};
                count_ = n;
            }
            changed_.notify_all();
        } catch (const Failed& failed) {
            next_whole_ = true;
            // What was under way is answered first.
            std::unique_lock held{mutex_};
            changed_.wait(held, [&] { return count_ == told_; });
            held.unlock();
            answer({.number = number, .reason = failed.what()});
        }
    }
    void paced(const Pace& pace) override { rate_ = pace, bends_ = true; }
    // What came after the last it has is of no use to whoever decodes: none refers to it from now on.
    void had(std::uint64_t number) override {
        for (auto& s : slots_) if (s && s->number > number) s.reset();
        if (std::ranges::none_of(slots_, held)) next_whole_ = true;
    }

private:
    struct Step {
        Commands makes, codes;
        Buffer   planes, bits, copied;
        Image    picture;
        Picture  given;
        bool     whole { false };
    };
    struct Slot { std::uint64_t number; std::int32_t order; };

    // The parameter sets, as the card writes them: it may have changed what it cannot do.
    void parameters() {
        const auto& can  = profile_->newer;
        const auto  ctb  = (can.ctbSizes & VK_VIDEO_ENCODE_H265_CTB_SIZE_64_BIT_KHR) != 0 ? 6u : (can.ctbSizes & VK_VIDEO_ENCODE_H265_CTB_SIZE_32_BIT_KHR) != 0 ? 5u : 4u;
        const auto  tbs  = can.transformBlockSizes;
        const auto  least = (tbs & VK_VIDEO_ENCODE_H265_TRANSFORM_BLOCK_SIZE_4_BIT_KHR) != 0 ? 2u : 3u;
        const auto  most  = std::min((tbs & VK_VIDEO_ENCODE_H265_TRANSFORM_BLOCK_SIZE_32_BIT_KHR) != 0 ? 5u : (tbs & VK_VIDEO_ENCODE_H265_TRANSFORM_BLOCK_SIZE_16_BIT_KHR) != 0 ? 4u : 3u, ctb);
        const auto  lights = std::uint64_t{coded_.width} * coded_.height, second = lights * as_.pace.rate / 1000;
        const auto& level  = *std::ranges::find_if(kLevels, [&](const Level& l) { return lights <= l.picture && second <= l.second; });
        StdVideoH265ProfileTierLevel tier{};
        tier.flags.general_tier_flag                  = as_.pace.bits == 0 || as_.pace.bits > level.bits;
        tier.flags.general_progressive_source_flag    = 1;
        tier.flags.general_frame_only_constraint_flag = 1;
        tier.general_profile_idc = profile_->encodes.stdProfileIdc;
        tier.general_level_idc   = std::min(level.level, can.maxLevelIdc);
        StdVideoH265DecPicBufMgr kept{};
        kept.max_dec_pic_buffering_minus1[0] = kKept;
        StdVideoH265VideoParameterSet video{};
        video.flags.vps_temporal_id_nesting_flag = 1, video.flags.vps_sub_layer_ordering_info_present_flag = 1;
        video.pDecPicBufMgr = &kept, video.pProfileTierLevel = &tier;
        StdVideoH265SequenceParameterSetVui shown{};
        shown.flags.video_signal_type_present_flag = shown.flags.colour_description_present_flag = 1;
        shown.video_format = 5, shown.colour_primaries = shown.transfer_characteristics = shown.matrix_coeffs = 1;
        StdVideoH265SequenceParameterSet s{};
        s.flags.sps_temporal_id_nesting_flag = s.flags.sps_sub_layer_ordering_info_present_flag = s.flags.vui_parameters_present_flag = 1;
        s.flags.sample_adaptive_offset_enabled_flag = (can.stdSyntaxFlags & VK_VIDEO_ENCODE_H265_STD_SAMPLE_ADAPTIVE_OFFSET_ENABLED_FLAG_SET_BIT_KHR) != 0;
        s.flags.amp_enabled_flag                    = 1;
        s.flags.strong_intra_smoothing_enabled_flag = 1;
        s.chroma_format_idc = laid_.halved ? STD_VIDEO_H265_CHROMA_FORMAT_IDC_420 : STD_VIDEO_H265_CHROMA_FORMAT_IDC_444;
        s.pic_width_in_luma_samples = coded_.width, s.pic_height_in_luma_samples = coded_.height;
        s.bit_depth_luma_minus8 = s.bit_depth_chroma_minus8 = laid_.deep ? 2 : 0;
        s.log2_max_pic_order_cnt_lsb_minus4          = 4;
        s.log2_diff_max_min_luma_coding_block_size   = static_cast<std::uint8_t>(ctb - 3);
        s.log2_min_luma_transform_block_size_minus2  = static_cast<std::uint8_t>(least - 2);
        s.log2_diff_max_min_luma_transform_block_size = static_cast<std::uint8_t>(most - least);
        s.max_transform_hierarchy_depth_inter = s.max_transform_hierarchy_depth_intra = static_cast<std::uint8_t>(std::min(ctb - least, 3u));
        const auto apart = laid_.halved ? 2u : 1u;
        s.conf_win_right_offset = (coded_.width - as_.width) / apart, s.conf_win_bottom_offset = (coded_.height - as_.height) / apart;
        s.flags.conformance_window_flag = s.conf_win_right_offset != 0 || s.conf_win_bottom_offset != 0;
        s.pProfileTierLevel = &tier, s.pDecPicBufMgr = &kept, s.pSequenceParameterSetVui = &shown;
        StdVideoH265PictureParameterSet p{};
        p.flags.cu_qp_delta_enabled_flag = 1;

        const VkVideoEncodeH265SessionParametersAddInfoKHR sets{.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_SESSION_PARAMETERS_ADD_INFO_KHR, .stdVPSCount = 1, .pStdVPSs = &video, .stdSPSCount = 1, .pStdSPSs = &s,
                                                                .stdPPSCount = 1, .pStdPPSs = &p};
        const VkVideoEncodeH265SessionParametersCreateInfoKHR newer{.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_SESSION_PARAMETERS_CREATE_INFO_KHR, .pNext = &kQuick, .maxStdVPSCount = 1, .maxStdSPSCount = 1,
                                                                    .maxStdPPSCount = 1, .pParametersAddInfo = &sets};
        const VkVideoSessionParametersCreateInfoKHR how{.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_CREATE_INFO_KHR, .pNext = &newer, .videoSession = session_.get()};
        VkVideoSessionParametersKHR it;
        check(card_->vk.vkCreateVideoSessionParametersKHR(card_->device, &how, nullptr, &it), "the card takes no such sequence");
        parameters_ = {card_, it, [](const Card& c, VkVideoSessionParametersKHR one) { c.vk.vkDestroyVideoSessionParametersKHR(c.device, one, nullptr); }};
        const VkVideoEncodeH265SessionParametersGetInfoKHR all{.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_SESSION_PARAMETERS_GET_INFO_KHR, .writeStdVPS = VK_TRUE, .writeStdSPS = VK_TRUE, .writeStdPPS = VK_TRUE};
        const VkVideoEncodeSessionParametersGetInfoKHR get{.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_SESSION_PARAMETERS_GET_INFO_KHR, .pNext = &all, .videoSessionParameters = it};
        std::size_t size = 0;
        check(card_->vk.vkGetEncodedVideoSessionParametersKHR(card_->device, &get, nullptr, &size, nullptr), "the card does not write its parameters");
        head_.resize(size);
        check(card_->vk.vkGetEncodedVideoSessionParametersKHR(card_->device, &get, nullptr, &size, head_.data()), "the card does not write its parameters");
        head_.resize(size);
    }

    // The pixels into planes, and these to where the encoder reads them.
    void makes(Step& step, const Picture& picture) {
        auto from = mapped_.at(picture.pixels, picture.holds);
        if (!from) {
            if (step.copied.bytes.size() < picture.pixels.size()) step.copied = buffer(card_, picture.pixels.size(), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Lies::here);
            std::ranges::copy(picture.pixels, step.copied.bytes.begin());
            from = Mapped::At{step.copied.buffer.get(), 0};
        }
        const auto into = step.makes.begin();
        const std::array numbers{as_.width, as_.height, from->word, picture.stride / 4, laid_.words(laid_.light_stride()), laid_.colours_at(), laid_.colours_stride()};
        change_->record(into, from->buffer, step.planes.buffer.get(), numbers, laid_.width / 64, laid_.height / 32);
        written(*card_, into, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
        const auto image = step.picture.image.get();
        turn(*card_, into, image, 0, 1, {VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT});
        const auto copies = laid_.copies(0);
        card_->vk.vkCmdCopyBufferToImage(into, step.planes.buffer.get(), image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 2, copies.data());
        turn(*card_, into, image, 0, 1, {VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_VIDEO_ENCODE_SRC_KHR, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_NONE, 0});
        card_->submit(*card_->computes, step.makes.end(), {}, {makes_.get(), ++made_});
    }

    // How it is to keep its pace, as Vulkan says it: for the card as it stands, and as it is to stand.
    struct Rates {
        VkVideoEncodeH265RateControlLayerInfoKHR newer_layer;
        VkVideoEncodeRateControlLayerInfoKHR     layer;
        VkVideoEncodeH265RateControlInfoKHR      newer;
        VkVideoEncodeRateControlInfoKHR          all;
    };
    void rates(const Pace& pace, Rates& r) const {
        r = {};
        r.all.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_RATE_CONTROL_INFO_KHR;
        if (pace.bits == 0 || (profile_->encoder.rateControlModes & VK_VIDEO_ENCODE_RATE_CONTROL_MODE_CBR_BIT_KHR) == 0) return void(r.all.rateControlMode = VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR);
        const auto bits = std::min<std::uint64_t>(pace.bits, profile_->encoder.maxBitrate);
        r.newer_layer = {.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_RATE_CONTROL_LAYER_INFO_KHR, .useMinQp = VK_TRUE, .minQp = {quality(pace), quality(pace), quality(pace)}};
        r.layer       = {.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_RATE_CONTROL_LAYER_INFO_KHR, .pNext = &r.newer_layer, .averageBitrate = bits, .maxBitrate = bits, .frameRateNumerator = pace.rate, .frameRateDenominator = 1000};
        r.newer       = {.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_RATE_CONTROL_INFO_KHR, .gopFrameCount = 0x7fffffff, .idrPeriod = 0x7fffffff, .consecutiveBFrameCount = 0, .subLayerCount = 1};
        r.all.pNext = &r.newer, r.all.rateControlMode = VK_VIDEO_ENCODE_RATE_CONTROL_MODE_CBR_BIT_KHR, r.all.layerCount = 1, r.all.pLayers = &r.layer;
        // Two pictures' share, so that none holds up what comes after it for longer.
        const auto room = std::max<std::uint32_t>(2'000'000 / pace.rate, 1);
        r.all.virtualBufferSizeInMs = room, r.all.initialVirtualBufferSizeInMs = room;
    }
    std::int32_t quality(const Pace& pace) const { return std::clamp(51 - static_cast<std::int32_t>(pace.quality) * 41 / 100, profile_->newer.minQp, profile_->newer.maxQp); }

    void codes(Step& step, const Picture& picture, std::uint64_t n) {
        const bool whole = picture.whole || next_whole_.exchange(false);
        if (whole) slots_ = {}, order_ = 0;
        // The one shown last before it is the nearest to it. What is kept goes from the nearest on.
        std::vector<std::uint32_t> kept;
        for (std::uint32_t i = 0; i < kSlots; ++i) if (slots_[i]) kept.push_back(i);
        std::ranges::sort(kept, std::greater{}, [&](std::uint32_t i) { return slots_[i]->order; });
        if (kept.size() > kKept) slots_[kept.back()].reset(), kept.pop_back();
        const auto free = static_cast<std::uint32_t>(std::ranges::find_if_not(slots_, held) - slots_.begin());
        const auto order = order_++;

        StdVideoH265ShortTermRefPicSet near{};
        near.num_negative_pics = static_cast<std::uint8_t>(kept.size());
        near.used_by_curr_pic_s0_flag = kept.empty() ? 0 : 1;
        for (std::int32_t last = order; const auto [i, slot] : kept | std::views::enumerate)
            near.delta_poc_s0_minus1[i] = static_cast<std::uint16_t>(last - slots_[slot]->order - 1), last = slots_[slot]->order;
        StdVideoEncodeH265ReferenceListsInfo lists{};
        std::ranges::fill(lists.RefPicList0, std::uint8_t{STD_VIDEO_H265_NO_REFERENCE_PICTURE});
        std::ranges::fill(lists.RefPicList1, std::uint8_t{STD_VIDEO_H265_NO_REFERENCE_PICTURE});
        if (!kept.empty()) lists.RefPicList0[0] = static_cast<std::uint8_t>(kept.front());

        std::array<VkVideoPictureResourceInfoKHR, kSlots>     lie{};
        std::array<StdVideoEncodeH265ReferenceInfo, kSlots>   said{};
        std::array<VkVideoEncodeH265DpbSlotInfoKHR, kSlots>   newer{};
        const auto slot = [&](std::uint32_t i, bool begins, std::int32_t at) {
            lie[i]  = {.sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR, .codedExtent = coded_, .baseArrayLayer = 0, .imageViewBinding = kept_.views[i].get()};
            said[i] = {.pic_type = begins ? STD_VIDEO_H265_PICTURE_TYPE_IDR : STD_VIDEO_H265_PICTURE_TYPE_P, .PicOrderCntVal = at};
            newer[i] = {.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_DPB_SLOT_INFO_KHR, .pStdReferenceInfo = &said[i]};
            return VkVideoReferenceSlotInfoKHR{.sType = VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR, .pNext = &newer[i], .slotIndex = static_cast<std::int32_t>(i), .pPictureResource = &lie[i]};
        };
        std::vector<VkVideoReferenceSlotInfoKHR> bound;
        for (const auto i : kept) bound.push_back(slot(i, slots_[i]->order == 0, slots_[i]->order));
        const auto own = slot(free, whole, order);
        bound.push_back(own);
        bound.back().slotIndex = -1;

        const auto into  = step.codes.begin();
        const auto query = static_cast<std::uint32_t>((n - 1) % kUnderWay);
        card_->vk.vkCmdResetQueryPool(into, queries_.get(), query, 1);
        constexpr auto kCodes = VK_PIPELINE_STAGE_2_VIDEO_ENCODE_BIT_KHR;
        constexpr auto kBoth  = VK_ACCESS_2_VIDEO_ENCODE_READ_BIT_KHR | VK_ACCESS_2_VIDEO_ENCODE_WRITE_BIT_KHR;
        if (begun_) written(*card_, into, kCodes, VK_ACCESS_2_VIDEO_ENCODE_WRITE_BIT_KHR, kCodes, kBoth);
        else turn(*card_, into, kept_.image.get(), 0, kSlots, {VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_VIDEO_ENCODE_DPB_KHR, VK_PIPELINE_STAGE_2_NONE, 0, kCodes, kBoth});
        Rates before, after;
        rates(stands_, before), rates(rate_, after);
        const VkVideoBeginCodingInfoKHR begins{.sType = VK_STRUCTURE_TYPE_VIDEO_BEGIN_CODING_INFO_KHR, .pNext = begun_ ? &before.all : nullptr, .videoSession = session_.get(), .videoSessionParameters = parameters_.get(),
                                               .referenceSlotCount = static_cast<std::uint32_t>(bound.size()), .pReferenceSlots = bound.data()};
        card_->vk.vkCmdBeginVideoCodingKHR(into, &begins);
        if (bends_ || !begun_) {
            auto quick = kQuick;
            quick.pNext = &after.all;
            VkVideoCodingControlInfoKHR control{.sType = VK_STRUCTURE_TYPE_VIDEO_CODING_CONTROL_INFO_KHR, .pNext = &after.all, .flags = VK_VIDEO_CODING_CONTROL_ENCODE_RATE_CONTROL_BIT_KHR};
            if (!begun_) control.pNext = &quick, control.flags |= VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR | VK_VIDEO_CODING_CONTROL_ENCODE_QUALITY_LEVEL_BIT_KHR;
            card_->vk.vkCmdControlVideoCodingKHR(into, &control);
            stands_ = rate_, bends_ = false, begun_ = true;
        }

        StdVideoEncodeH265SliceSegmentHeader header{};
        header.flags.first_slice_segment_in_pic_flag = 1;
        header.flags.slice_sao_luma_flag = header.flags.slice_sao_chroma_flag = (profile_->newer.stdSyntaxFlags & VK_VIDEO_ENCODE_H265_STD_SAMPLE_ADAPTIVE_OFFSET_ENABLED_FLAG_SET_BIT_KHR) != 0;
        header.slice_type = whole ? STD_VIDEO_H265_SLICE_TYPE_I : STD_VIDEO_H265_SLICE_TYPE_P, header.MaxNumMergeCand = 5;
        const VkVideoEncodeH265NaluSliceSegmentInfoKHR slice{.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_NALU_SLICE_SEGMENT_INFO_KHR,
                                                             .constantQp = after.all.rateControlMode == VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR ? quality(rate_) : 0, .pStdSliceSegmentHeader = &header};
        StdVideoEncodeH265PictureInfo about{};
        about.flags.is_reference = about.flags.pic_output_flag = 1;
        about.flags.IrapPicFlag  = whole;
        about.pic_type = whole ? STD_VIDEO_H265_PICTURE_TYPE_IDR : STD_VIDEO_H265_PICTURE_TYPE_P, about.PicOrderCntVal = order;
        about.pRefLists = &lists, about.pShortTermRefPicSet = &near;
        const VkVideoEncodeH265PictureInfoKHR newest{.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_PICTURE_INFO_KHR, .naluSliceSegmentEntryCount = 1, .pNaluSliceSegmentEntries = &slice, .pStdPictureInfo = &about};
        const VkVideoEncodeInfoKHR encode{.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_INFO_KHR, .pNext = &newest, .dstBuffer = step.bits.buffer.get(), .dstBufferRange = step.bits.bytes.size(),
                                          .srcPictureResource = {.sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR, .codedExtent = coded_, .imageViewBinding = step.picture.views[0].get()},
                                          .pSetupReferenceSlot = &own, .referenceSlotCount = kept.empty() ? 0u : 1u, .pReferenceSlots = bound.data(),
                                          .precedingExternallyEncodedBytes = whole && (profile_->encoder.flags & VK_VIDEO_ENCODE_CAPABILITY_PRECEDING_EXTERNALLY_ENCODED_BYTES_BIT_KHR) != 0 ? static_cast<std::uint32_t>(head_.size()) : 0};
        card_->vk.vkCmdBeginQuery(into, queries_.get(), query, 0);
        card_->vk.vkCmdEncodeVideoKHR(into, &encode);
        card_->vk.vkCmdEndQuery(into, queries_.get(), query);
        const VkVideoEndCodingInfoKHR ends{.sType = VK_STRUCTURE_TYPE_VIDEO_END_CODING_INFO_KHR};
        card_->vk.vkCmdEndVideoCodingKHR(into, &ends);
        written(*card_, into, kCodes, VK_ACCESS_2_VIDEO_ENCODE_WRITE_BIT_KHR, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
        card_->submit(queue_, step.codes.end(), {{makes_.get(), made_, kCodes}}, {codes_.get(), n});
        slots_[free] = Slot{picture.number, order};
        step.whole   = whole;
    }

    // On a thread of its own: each as soon as it is there.
    void tells(std::stop_token) {
        while (true) {
            {
                std::unique_lock held{mutex_};
                changed_.wait(held, [&] { return count_ != told_ || leaves_; });
                if (count_ == told_) return;
            }
            const auto query = static_cast<std::uint32_t>(told_ % kUnderWay);
            auto&      step  = steps_[query];
            const auto given = std::move(step.given);
            Answer     out{.number = given.number, .whole = step.whole};
            struct { std::uint32_t offset, bytes; std::int32_t status; } became{};
            if (!comes(*card_, codes_.get(), told_ + 1)) out.reason = "the card does not come to an end";
            else if (card_->vk.vkGetQueryPoolResults(card_->device, queries_.get(), query, 1, sizeof became, &became, sizeof became, VK_QUERY_RESULT_WITH_STATUS_BIT_KHR) != VK_SUCCESS || became.status <= 0)
                out.reason = std::format("the card did not encode the picture (Vulkan says {})", became.status);
            else {
                const auto head = step.whole ? std::span<const std::byte>{head_} : std::span<const std::byte>{};
                if (head.size() + became.bytes > given.bytes.size()) out.reason = std::format("{} bytes do not hold the picture", given.bytes.size());
                else {
                    std::ranges::copy(head, given.bytes.begin());
                    std::ranges::copy(step.bits.bytes.subspan(became.offset, became.bytes), given.bytes.begin() + static_cast<std::ptrdiff_t>(head.size()));
                    out.bytes = static_cast<std::uint32_t>(head.size() + became.bytes);
                }
            }
            if (!out.reason.empty()) next_whole_ = true;
            answer(std::move(out));
            {
                const std::scoped_lock held{mutex_};
                ++told_;
            }
            changed_.notify_all();
        }
    }

    static constexpr VkVideoEncodeQualityLevelInfoKHR kQuick{.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_QUALITY_LEVEL_INFO_KHR, .qualityLevel = 0};

    Cards                                   card_;
    Queue&                                  queue_;
    std::unique_ptr<Profile>                profile_;
    Open                                    as_;
    VkExtent2D                              coded_ {};
    Laid                                    laid_ {};
    std::optional<Change>                   change_;
    Mapped                                  mapped_;
    Made<VkSemaphore>                       makes_, codes_;
    std::vector<Made<VkDeviceMemory>>       session_memory_;
    Made<VkVideoSessionKHR>                 session_;
    Made<VkVideoSessionParametersKHR>       parameters_;
    std::vector<std::byte>                  head_;
    Image                                   kept_;
    Made<VkQueryPool>                       queries_;
    std::array<Step, kUnderWay>             steps_;
    std::array<std::optional<Slot>, kSlots> slots_ {};
    std::int32_t                            order_ { 0 };
    std::atomic<bool>                       next_whole_ { true };
    Pace                                    rate_ {}, stands_ {};
    bool                                    bends_ { true }, begun_ { false };
    std::mutex                              mutex_;
    std::condition_variable                 changed_;
    std::uint64_t                           made_ { 0 };             // what was given to `makes_`
    std::uint64_t                           count_ { 0 }, told_ { 0 };
    bool                                    leaves_ { false };
    std::jthread                            answers_;
};

}  // namespace

std::unique_ptr<Coder> encoder(Cards card, std::unique_ptr<Profile> profile, const Open& as, Answers answers) { return std::make_unique<Encoder>(std::move(card), std::move(profile), as, std::move(answers)); }

}  // namespace openhal::codec
