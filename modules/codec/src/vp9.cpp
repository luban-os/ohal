// VP9, encoded and decoded with libvpx.
module openhal.codec.vp9;

import std;
import mcpplibs.mwrap.libvpx;
import mcpplibs.mwrap.libvpx.macros;
import openhal.codec.colours;

namespace openhal::codec {

namespace {

namespace vpx = mcpplibs::mwrap::libvpx;
using namespace mcpplibs::mwrap::libvpx;

constexpr std::uint32_t kKinds = kind::halved | kind::full;

std::string why(const vpx_codec_ctx_t& context, std::string_view what) {
    const auto* const more = vpx_codec_error_detail(&context);
    return std::format("{}: {}", what, more ? more : vpx_codec_error(&context));
}

unsigned threads(std::uint32_t width) { return std::clamp(std::min(std::thread::hardware_concurrency(), width / 240), 1u, 16u); }

class Encoder final : public InTurn {
public:
    Encoder(const Open& as, Answers answers) : InTurn{std::move(answers)}, as_{as}, halved_{as.kind == kind::halved} {
        auto* const how = vpx_codec_vp9_cx();
        if (vpx_codec_enc_config_default(how, &config_, 0) != VPX_CODEC_OK) throw std::runtime_error{"VP9 has no settings"};
        config_.g_profile         = halved_ ? 0 : 1;
        config_.g_w               = as.width;
        config_.g_h               = as.height;
        config_.g_timebase        = {1, kSecond};
        config_.g_lag_in_frames   = 0;             // nothing waits for what comes after it
        config_.g_threads         = threads(as.width);
        config_.g_error_resilient = 0;
        config_.kf_mode           = VPX_KF_DISABLED;
        config_.rc_dropframe_thresh = 0;
        config_.rc_undershoot_pct = config_.rc_overshoot_pct = 50;
        config_.rc_buf_initial_sz = 100, config_.rc_buf_optimal_sz = 100, config_.rc_buf_sz = 200;
        rates(as.pace);
        if (vpx_codec_enc_init_ver(&context_, how, &config_, 0, macros::VPX_ENCODER_ABI_VERSION) != VPX_CODEC_OK) throw std::runtime_error{why(context_, "VP9 is not encoded")};
        const auto set = [&](int what, int to) { vpx_codec_control_(&context_, what, to); };
        set(VP8E_SET_CPUUSED, 9);
        set(VP9E_SET_TILE_COLUMNS, std::bit_width(config_.g_threads) - 1);
        set(VP9E_SET_ROW_MT, 1);
        set(VP9E_SET_TUNE_CONTENT, VP9E_CONTENT_SCREEN);
        set(VP9E_SET_COLOR_SPACE, VPX_CS_BT_709);
        set(VP9E_SET_COLOR_RANGE, VPX_CR_STUDIO_RANGE);
        good(as.pace);
        image_ = vpx_img_alloc(nullptr, halved_ ? VPX_IMG_FMT_I420 : VPX_IMG_FMT_I444, as.width, as.height, 64);
        if (!image_) throw std::runtime_error{"there is no memory for a picture"};
        begin();
    }
    ~Encoder() override {
        end();
        vpx_img_free(image_);
        vpx_codec_destroy(&context_);
    }

protected:
    void one(Picture picture) override { answer(made(picture)); }
    void paced(const Pace& pace) override {
        rates(pace);
        vpx_codec_enc_config_set(&context_, &config_);
        good(pace);
    }
    void had(std::uint64_t number) override { next_whole_ |= number != last_; }

private:
    Answer made(const Picture& picture) {
        Answer out{.number = picture.number};
        to_planes(picture.pixels, picture.stride, as_.width, as_.height, halved_, {{image_->planes[0], image_->planes[1], image_->planes[2]}, strides(*image_)});
        picture.read();
        const auto step = static_cast<unsigned long>(std::max<std::uint64_t>(std::uint64_t{kSecond} * 1000 / pace_.rate, 1));
        const auto flags = picture.whole || next_whole_ ? static_cast<vpx_enc_frame_flags_t>(macros::VPX_EFLAG_FORCE_KF) : 0;
        if (vpx_codec_encode(&context_, image_, when_, step, flags, macros::VPX_DL_REALTIME) != VPX_CODEC_OK) return out.reason = why(context_, "the picture was not encoded"), out;
        when_ += static_cast<vpx_codec_pts_t>(step);
        next_whole_ = false;
        vpx_codec_iter_t at = nullptr;
        while (const auto* packet = vpx_codec_get_cx_data(&context_, &at)) {
            if (packet->kind != VPX_CODEC_CX_FRAME_PKT) continue;
            const auto& frame = packet->data.frame;
            if (frame.sz > picture.bytes.size() - out.bytes) return next_whole_ = true, Answer{.number = picture.number, .reason = std::format("{} bytes do not hold the picture", picture.bytes.size())};
            std::memcpy(picture.bytes.data() + out.bytes, frame.buf, frame.sz);
            out.bytes += static_cast<std::uint32_t>(frame.sz);
            out.whole |= (frame.flags & macros::VPX_FRAME_IS_KEY) != 0;
        }
        last_ = picture.number;
        if (out.bytes == 0) out.reason = "the encoder left the picture out";
        return out;
    }
    static constexpr int kSecond = 1'000'000;
    static std::array<std::size_t, 3> strides(const vpx_image_t& i) { return {static_cast<std::size_t>(i.stride[0]), static_cast<std::size_t>(i.stride[1]), static_cast<std::size_t>(i.stride[2])}; }
    static int level(std::uint32_t quality) { return static_cast<int>((100 - quality) * 56 / 99 + 4); }    // of its 0 to 63, which is the worst
    void rates(const Pace& pace) {
        pace_ = pace;
        config_.rc_end_usage      = pace.bits == 0 ? VPX_Q : VPX_CBR;
        config_.rc_target_bitrate = pace.bits == 0 ? 0 : static_cast<unsigned>(std::clamp<std::uint64_t>(pace.bits / 1000, 1, 2'000'000));
        config_.rc_min_quantizer  = pace.bits == 0 ? 0 : static_cast<unsigned>(level(pace.quality));
        config_.rc_max_quantizer  = 63;
    }
    void good(const Pace& pace) {
        vpx_codec_control_(&context_, static_cast<int>(VP8E_SET_CQ_LEVEL), level(pace.quality));
        // A whole picture takes four times its share at most, so that what comes after it is not held up.
        vpx_codec_control_(&context_, static_cast<int>(VP8E_SET_MAX_INTRA_BITRATE_PCT), pace.bits == 0 ? 0u : 400u);
    }

    Open                as_;
    bool                halved_;
    Pace                pace_ {};
    vpx_codec_enc_cfg_t config_ {};
    vpx_codec_ctx_t     context_ {};
    vpx_image_t*        image_ { nullptr };
    vpx_codec_pts_t     when_ { 0 };
    std::uint64_t       last_ { 0 };
    bool                next_whole_ { true };
};

// What libvpx makes room for first is the size a picture says it has, and that is whatever its sender wrote. So each picture within some bytes is looked at
// before (VP9 bitstream specification, 6.2): one that says another size than this, and does not take that of one before it, is none.
class Bits {
public:
    explicit Bits(std::span<const std::byte> of) : of_{of} {}
    std::uint32_t take(int count) {
        std::uint32_t out = 0;
        for (; count > 0; --count, ++at_) out = out << 1 | (at_ / 8 < of_.size() ? std::to_integer<std::uint32_t>(of_[at_ / 8]) >> (7 - at_ % 8) & 1 : 0);
        return out;
    }

private:
    std::span<const std::byte> of_;
    std::size_t                at_ { 0 };
};
bool has_size(std::span<const std::byte> picture, std::uint32_t width, std::uint32_t height) {
    Bits bits{picture};
    if (bits.take(2) != 2) return false;
    const auto low = bits.take(1), profile = low | bits.take(1) << 1;
    if (profile == 3) bits.take(1);
    if (bits.take(1)) return true;    // one that was decoded before is shown
    const bool refers = bits.take(1), shown = bits.take(1), resilient = bits.take(1);
    const bool alone  = refers && !shown && bits.take(1);
    if (refers && !resilient) bits.take(2);
    if (!refers || alone) {
        if (bits.take(24) != 0x498342) return false;
        if (!refers || profile != 0) {
            if (profile >= 2) bits.take(1);
            const bool rgb = bits.take(3) == 7;
            if (!rgb) bits.take(1);
            if (profile % 2 == 1) bits.take(rgb ? 1 : 3);
        }
        if (alone) bits.take(8);
    } else {
        bits.take(8 + 3 * 4);
        for (int i = 0; i < 3; ++i)
            if (bits.take(1)) return true;
    }
    const auto w = bits.take(16) + 1, h = bits.take(16) + 1;
    return w == width && h == height;
}
// The pictures within them, by the index at their end; where there is none they are one, and one is written, so that nothing after that one is read.
std::optional<std::vector<std::byte>> looked_at(std::span<const std::byte> bytes, std::uint32_t width, std::uint32_t height) {
    if (bytes.empty() || bytes.size() > std::numeric_limits<std::uint32_t>::max() - 6) return std::nullopt;
    std::vector<std::byte> out{bytes.begin(), bytes.end()};
    const auto last = std::to_integer<std::uint32_t>(bytes.back());
    if ((last & 0xe0) != 0xc0) {
        if (!has_size(bytes, width, height)) return std::nullopt;
        constexpr std::byte kOne{0xd8};    // one picture, its size in four bytes
        out.push_back(kOne);
        for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::byte>(bytes.size() >> (8 * i)));
        out.push_back(kOne);
        return out;
    }
    const std::size_t count = (last & 7) + 1, of = (last >> 3 & 3) + 1, index = 2 + count * of;
    if (bytes.size() < index || bytes[bytes.size() - index] != bytes.back()) return std::nullopt;
    auto       sizes = bytes.subspan(bytes.size() - index + 1);
    auto       left  = bytes.first(bytes.size() - index);
    for (std::size_t i = 0; i < count; ++i, sizes = sizes.subspan(of)) {
        std::size_t size = 0;
        for (std::size_t k = 0; k < of; ++k) size |= std::to_integer<std::size_t>(sizes[k]) << (8 * k);
        if (size > left.size() || (size != 0 && !has_size(left.first(size), width, height))) return std::nullopt;
        left = left.subspan(size);
    }
    return out;
}

class Decoder final : public InTurn {
public:
    Decoder(const Open& as, Answers answers) : InTurn{std::move(answers)}, as_{as} {
        const vpx_codec_dec_cfg_t config{.threads = threads(as.width), .w = as.width, .h = as.height};
        if (vpx_codec_dec_init_ver(&context_, vpx_codec_vp9_dx(), &config, 0, macros::VPX_DECODER_ABI_VERSION) != VPX_CODEC_OK) throw std::runtime_error{why(context_, "VP9 is not decoded")};
        begin();
    }
    ~Decoder() override {
        end();
        vpx_codec_destroy(&context_);
    }

protected:
    void one(Picture picture) override { answer(read(picture)); }

private:
    Answer read(const Picture& picture) {
        Answer out{.number = picture.number};
        const auto* const bytes = reinterpret_cast<const std::uint8_t*>(picture.bytes.data());
        const auto        size  = static_cast<unsigned>(picture.bytes.size());
        vpx_codec_stream_info_t about{.sz = sizeof about};
        out.whole = vpx_codec_peek_stream_info(vpx_codec_vp9_dx(), bytes, size, &about) == VPX_CODEC_OK && about.is_kf != 0;
        if (broken_ && !out.whole) return out.reason = "a picture before it is missing", out;
        broken_ = true;
        if (out.whole && (about.w != as_.width || about.h != as_.height)) return out.reason = std::format("the picture is {} by {}", about.w, about.h), out;
        const auto known = looked_at(picture.bytes, as_.width, as_.height);
        if (!known) return out.reason = "a picture within it says another size, or is none", out;
        if (vpx_codec_decode(&context_, reinterpret_cast<const std::uint8_t*>(known->data()), static_cast<unsigned>(known->size()), nullptr, 0) != VPX_CODEC_OK) return out.reason = why(context_, "the picture is not one"), out;
        vpx_codec_iter_t at = nullptr;
        const vpx_image_t* image = nullptr;
        while (const auto* next = vpx_codec_get_frame(&context_, &at)) image = next;
        if (!image) return out.reason = "the bytes hold no picture", out;
        const bool halved = image->fmt == VPX_IMG_FMT_I420;
        if (image->d_w != as_.width || image->d_h != as_.height || (!halved && image->fmt != VPX_IMG_FMT_I444)) return out.reason = "the picture is of another size or kind", out;
        to_pixels({{image->planes[0], image->planes[1], image->planes[2]}, {static_cast<std::size_t>(image->stride[0]), static_cast<std::size_t>(image->stride[1]), static_cast<std::size_t>(image->stride[2])}},
                  halved, as_.width, as_.height, picture.pixels, picture.stride);
        broken_ = false;
        return out;
    }

    Open            as_;
    vpx_codec_ctx_t context_ {};
    bool            broken_ { true };
};

class Program final : public Backend {
public:
    std::vector<Codec> codecs() override {
        Codec one{.device = {.kind = Kind::Codec, .id = "program-vp9", .name = "VP9, by a program"}};
        for (const auto way : {Way::encodes, Way::decodes}) one.can.push_back({.form = std::string{form::vp9}, .way = way, .kinds = kKinds, .width = 8192, .height = 8192});
        return {std::move(one)};
    }
    std::expected<std::unique_ptr<Coder>, std::string> open(const std::string&, const Open& as, Answers answers) override {
        try {
            if (as.way == Way::encodes) return std::make_unique<Encoder>(as, std::move(answers));
            return std::make_unique<Decoder>(as, std::move(answers));
        } catch (const std::runtime_error& e) {
            return std::unexpected(e.what());
        }
    }
};

}  // namespace

std::unique_ptr<Backend> by_program() { return std::make_unique<Program>(); }

}  // namespace openhal::codec
