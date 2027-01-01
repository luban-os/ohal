// The video hardware of a Mac, by VideoToolbox.
module;
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <VideoToolbox/VideoToolbox.h>
#include <dispatch/dispatch.h>
module openhal.codec.system;

import std;
import openhal.codec.units;

namespace openhal::codec {

namespace {

// What Core Foundation counts, let go with this.
template <class T>
class Ref {
public:
    Ref() = default;
    explicit Ref(T it) : it_{it} {}
    Ref(Ref&& o) noexcept : it_{std::exchange(o.it_, nullptr)} {}
    Ref& operator=(Ref&& o) noexcept { return std::swap(it_, o.it_), *this; }
    ~Ref() { if (it_) CFRelease(it_); }
    T get() const { return it_; }
    explicit operator bool() const { return it_ != nullptr; }
    T* into() { return &(*this = Ref{}).it_; }

private:
    T it_ { nullptr };
};
Ref<CFNumberRef> number(double v) { return Ref{CFNumberCreate(nullptr, kCFNumberDoubleType, &v)}; }
Ref<CFNumberRef> number(std::int64_t v) { return Ref{CFNumberCreate(nullptr, kCFNumberSInt64Type, &v)}; }
Ref<CFDictionaryRef> dictionary(std::initializer_list<std::pair<CFStringRef, CFTypeRef>> of) {
    std::vector<const void*> keys, values;
    for (const auto& [k, v] : of) keys.push_back(k), values.push_back(v);
    return Ref{CFDictionaryCreate(nullptr, keys.data(), values.data(), static_cast<CFIndex>(of.size()), &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks)};
}

std::string why(std::string_view what, OSStatus status) { return std::format("{} (VideoToolbox says {})", what, static_cast<int>(status)); }

struct Form { std::string_view name; CMVideoCodecType type; std::uint32_t kinds, width, height; };
constexpr std::array kForms{Form{form::hevc, kCMVideoCodecType_HEVC, kind::halved | kind::deep, 8192, 4320}, Form{form::h264, kCMVideoCodecType_H264, kind::halved, 4096, 2304}};
const Form& form_of(std::string_view name) { return *std::ranges::find(kForms, name, &Form::name); }

OSType pixels_of(std::uint32_t kind) { return kind == kind::deep ? kCVPixelFormatType_ARGB2101010LEPacked : kCVPixelFormatType_32BGRA; }

// Rows from one place to another, by several processors: 33 megabytes of a picture of 3840 by 2160 are too many for one in its time.
struct Across { const std::byte* from; std::size_t from_stride; std::byte* to; std::size_t to_stride, row, rows; };
void copy(const Across& all) {
    constexpr std::size_t kParts = 8;
    dispatch_apply_f(kParts, DISPATCH_APPLY_AUTO, const_cast<Across*>(&all), [](void* of, std::size_t part) {
        const auto& a = *static_cast<const Across*>(of);
        for (auto y = a.rows * part / kParts; y < a.rows * (part + 1) / kParts; ++y) std::memcpy(a.to + y * a.to_stride, a.from + y * a.from_stride, a.row);
    });
}

constexpr std::array kCode{std::byte{0}, std::byte{0}, std::byte{0}, std::byte{1}};

class Encoder final : public InTurn {
public:
    Encoder(const Open& as, Answers answers) : InTurn{std::move(answers)}, as_{as}, type_{form_of(as.form).type}, pace_{as.pace} {
        if (const auto r = begins()) throw std::runtime_error{why("the hardware does not encode it", r)};
        begin();
    }
    ~Encoder() override {
        end();
        ends();
    }

protected:
    void one(Picture picture) override {
        if (!session_)
            if (const auto r = begins()) return answer({.number = picture.number, .reason = why("the hardware does not encode it any more", r)});
        Ref<CVPixelBufferRef> into;
        if (const auto r = CVPixelBufferPoolCreatePixelBuffer(nullptr, VTCompressionSessionGetPixelBufferPool(session_.get()), into.into())) return answer({.number = picture.number, .reason = why("there is no place for a picture", r)});
        CVPixelBufferLockBaseAddress(into.get(), 0);
        copy({picture.pixels.data(), picture.stride, static_cast<std::byte*>(CVPixelBufferGetBaseAddress(into.get())), CVPixelBufferGetBytesPerRow(into.get()), std::size_t{as_.width} * 4, as_.height});
        CVPixelBufferUnlockBaseAddress(into.get(), 0);
        picture.read();
        // Its colours are those of the sequence: without a word of it they are taken for another standard's, and changed.
        for (const auto& [what, is] : {std::pair{kCVImageBufferYCbCrMatrixKey, kCVImageBufferYCbCrMatrix_ITU_R_709_2}, std::pair{kCVImageBufferColorPrimariesKey, kCVImageBufferColorPrimaries_ITU_R_709_2},
                                       std::pair{kCVImageBufferTransferFunctionKey, kCVImageBufferTransferFunction_ITU_R_709_2}})
            CVBufferSetAttachment(into.get(), what, is, kCVAttachmentMode_ShouldPropagate);
        const bool whole = picture.whole || next_whole_.exchange(false);
        const auto asked = whole ? dictionary({{kVTEncodeFrameOptionKey_ForceKeyFrame, kCFBooleanTrue}}) : Ref<CFDictionaryRef>{};
        when_ += std::max<std::int64_t>(1'000'000'000 / pace_.rate, 1);    // microseconds
        last_ = picture.number;
        const auto number = picture.number;
        auto held = std::make_unique<Picture>(std::move(picture));
        if (const auto r = VTCompressionSessionEncodeFrame(session_.get(), into.get(), CMTimeMake(when_, 1'000'000), kCMTimeInvalid, asked.get(), held.get(), nullptr)) {
            next_whole_ = true;
            return answer({.number = number, .reason = why("the picture was not encoded", r)});
        }
        static_cast<void>(held.release());    // `coded` has it
    }
    void paced(const Pace& pace) override {
        const bool other = (pace.bits == 0) != (pace_.bits == 0);
        pace_ = pace;
        if (other) return ends();    // the next picture begins it anew
        // The system's service waits for itself for ever where it is told otherwise while a picture is with it.
        if (session_) VTCompressionSessionCompleteFrames(session_.get(), kCMTimeInvalid), keeps();
    }
    void had(std::uint64_t number) override { if (number != last_) next_whole_ = true; }

private:
    // The sequence as the system has it.
    OSStatus begins() {
        const auto only = dictionary({{kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder, kCFBooleanTrue}});
        const auto surface = dictionary({});
        const auto format = number(std::int64_t{pixels_of(as_.kind)}), width = number(std::int64_t{as_.width}), height = number(std::int64_t{as_.height});
        const auto given = dictionary({{kCVPixelBufferPixelFormatTypeKey, format.get()}, {kCVPixelBufferWidthKey, width.get()}, {kCVPixelBufferHeightKey, height.get()}, {kCVPixelBufferIOSurfacePropertiesKey, surface.get()}});
        if (const auto r = VTCompressionSessionCreate(nullptr, static_cast<int>(as_.width), static_cast<int>(as_.height), type_, only.get(), given.get(), nullptr, &Encoder::coded, this, session_.into())) return r;
        set(kVTCompressionPropertyKey_RealTime, kCFBooleanTrue);
        set(kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse);
        set(kVTCompressionPropertyKey_PrioritizeEncodingSpeedOverQuality, kCFBooleanTrue);
        set(kVTCompressionPropertyKey_MaxKeyFrameInterval, number(std::int64_t{1} << 30).get());
        set(kVTCompressionPropertyKey_ColorPrimaries, kCMFormatDescriptionColorPrimaries_ITU_R_709_2);
        set(kVTCompressionPropertyKey_TransferFunction, kCMFormatDescriptionTransferFunction_ITU_R_709_2);
        set(kVTCompressionPropertyKey_YCbCrMatrix, kCMFormatDescriptionYCbCrMatrix_ITU_R_709_2);
        const auto matrix = dictionary({{kVTPixelTransferPropertyKey_DestinationYCbCrMatrix, kCVImageBufferYCbCrMatrix_ITU_R_709_2}});
        set(kVTCompressionPropertyKey_PixelTransferProperties, matrix.get());
        set(kVTCompressionPropertyKey_ProfileLevel, type_ == kCMVideoCodecType_H264 ? kVTProfileLevel_H264_High_AutoLevel : as_.kind == kind::deep ? kVTProfileLevel_HEVC_Main10_AutoLevel : kVTProfileLevel_HEVC_Main_AutoLevel);
        keeps();
        VTCompressionSessionPrepareToEncodeFrames(session_.get());
        next_whole_ = true;
        return 0;
    }
    void ends() {
        if (!session_.get()) return;
        VTCompressionSessionCompleteFrames(session_.get(), kCMTimeInvalid);
        VTCompressionSessionInvalidate(session_.get());
        session_ = {};
    }
    // One that is told how good a picture has to be looks at no limit, and cannot be told otherwise afterwards.
    void keeps() {
        set(kVTCompressionPropertyKey_ExpectedFrameRate, number(pace_.rate / 1000.0).get());
        if (pace_.bits == 0) return set(kVTCompressionPropertyKey_Quality, number(pace_.quality / 100.0).get());
        set(kVTCompressionPropertyKey_MinAllowedFrameQP, number(std::int64_t{51 - pace_.quality * 41 / 100}).get());
        set(kVTCompressionPropertyKey_AverageBitRate, number(static_cast<std::int64_t>(pace_.bits)).get());
        // And at most twice that in a tenth of a second: more, and a picture holds up those after it; less, and it leaves some out.
        const auto bytes = number(static_cast<std::int64_t>(pace_.bits / 8 / 5)), seconds = number(0.1);
        const std::array<const void*, 2> limit{bytes.get(), seconds.get()};
        set(kVTCompressionPropertyKey_DataRateLimits, Ref{CFArrayCreate(nullptr, const_cast<const void**>(limit.data()), 2, &kCFTypeArrayCallBacks)}.get());
    }
    void set(CFStringRef what, CFTypeRef to) { VTSessionSetProperty(session_.get(), what, to); }

    static void coded(void* self, void* frame, OSStatus status, VTEncodeInfoFlags flags, CMSampleBufferRef sample) { static_cast<Encoder*>(self)->take(std::unique_ptr<Picture>{static_cast<Picture*>(frame)}, status, flags, sample); }
    void take(std::unique_ptr<Picture> picture, OSStatus status, VTEncodeInfoFlags flags, CMSampleBufferRef sample) {
        Answer out{.number = picture->number};
        const auto no = [&](std::string reason) { next_whole_ = true, out.bytes = 0, out.reason = std::move(reason), answer(std::move(out)); };
        if (status != 0) return no(why("the picture was not encoded", status));
        if ((flags & kVTEncodeInfo_FrameDropped) != 0 || !sample) return out.reason = "the encoder left the picture out", answer(std::move(out));
        const auto about = CMSampleBufferGetSampleAttachmentsArray(sample, false);
        out.whole = !about || CFArrayGetCount(about) == 0 || !CFDictionaryContainsKey(static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(about, 0)), kCMSampleAttachmentKey_NotSync);
        const auto put = [&](const void* bytes, std::size_t count) {
            if (out.bytes + kCode.size() + count > picture->bytes.size()) return false;
            std::ranges::copy(kCode, picture->bytes.begin() + out.bytes);
            std::memcpy(picture->bytes.data() + out.bytes + kCode.size(), bytes, count);
            out.bytes += static_cast<std::uint32_t>(kCode.size() + count);
            return true;
        };
        const std::string little = std::format("{} bytes do not hold the picture", picture->bytes.size());
        if (out.whole) {
            const auto format = CMSampleBufferGetFormatDescription(sample);
            const auto get = type_ == kCMVideoCodecType_H264 ? &CMVideoFormatDescriptionGetH264ParameterSetAtIndex : &CMVideoFormatDescriptionGetHEVCParameterSetAtIndex;
            std::size_t count = 0;
            get(format, 0, nullptr, nullptr, &count, nullptr);
            for (std::size_t i = 0; i < count; ++i) {
                const std::uint8_t* bytes = nullptr;
                std::size_t         size  = 0;
                if (get(format, i, &bytes, &size, nullptr, nullptr) == 0 && !put(bytes, size)) return no(little);
            }
        }
        // Each unit has its length before it, in four bytes from the highest.
        const auto block = CMSampleBufferGetDataBuffer(sample);
        const auto all   = CMBlockBufferGetDataLength(block);
        std::vector<std::byte> kept;
        char* at = nullptr;
        std::size_t run = 0;
        if (CMBlockBufferGetDataPointer(block, 0, &run, nullptr, &at) != 0 || run != all) kept.resize(all), CMBlockBufferCopyDataBytes(block, 0, all, kept.data()), at = reinterpret_cast<char*>(kept.data());
        for (std::size_t i = 0; i + 4 <= all;) {
            std::uint32_t size;
            std::memcpy(&size, at + i, 4);
            size = std::byteswap(size);
            if (size > all - i - 4) break;
            if (!put(at + i + 4, size)) return no(little);
            i += 4 + size;
        }
        answer(std::move(out));
    }

    Open                     as_;
    CMVideoCodecType         type_;
    Ref<VTCompressionSessionRef> session_;
    Pace                     pace_ {};
    std::int64_t             when_ { 0 };
    std::uint64_t            last_ { 0 };
    std::atomic<bool>        next_whole_ { true };
};

class Decoder final : public InTurn {
public:
    Decoder(const Open& as, Answers answers) : InTurn{std::move(answers)}, as_{as}, newer_{as.form == form::hevc} { begin(); }
    ~Decoder() override {
        end();
        let_go();
    }

protected:
    void one(Picture picture) override {
        const auto no = [&](std::string reason, bool whole = false) { broken_ = true, answer({.number = picture.number, .whole = whole, .reason = std::move(reason)}); };
        std::vector<Written> parameters, parts;
        bool whole = false;
        for (const auto& unit : units_of(picture.bytes, newer_)) {
            if (unit.is == Unit::video_parameters || unit.is == Unit::sequence_parameters || unit.is == Unit::picture_parameters) parameters.push_back(unit);
            else if (unit.is != Unit::other) parts.push_back(unit), whole |= unit.is == Unit::whole;
        }
        if (parts.empty()) return no("the bytes hold no picture");
        if (broken_ && !whole) return no("a picture before it is missing");
        if (whole && !parameters.empty())
            if (const auto made = knows(parameters); !made) return no(made.error(), true);
        if (!session_) return no("nothing says what the sequence is", whole);
        broken_ = false;

        std::size_t size = 0;
        for (const auto& p : parts) size += 4 + p.bytes.size();
        Ref<CMBlockBufferRef> block;
        Ref<CMSampleBufferRef> sample;
        if (const auto r = CMBlockBufferCreateWithMemoryBlock(nullptr, nullptr, size, nullptr, nullptr, 0, size, kCMBlockBufferAssureMemoryNowFlag, block.into())) return no(why("there is no memory for it", r), whole);
        for (std::size_t at = 0; const auto& p : parts) {
            const auto length = std::byteswap(static_cast<std::uint32_t>(p.bytes.size()));
            CMBlockBufferReplaceDataBytes(&length, block.get(), at, 4);
            CMBlockBufferReplaceDataBytes(p.bytes.data(), block.get(), at + 4, p.bytes.size());
            at += 4 + p.bytes.size();
        }
        if (const auto r = CMSampleBufferCreateReady(nullptr, block.get(), format_.get(), 1, 0, nullptr, 1, &size, sample.into())) return no(why("the picture is not one", r), whole);
        const auto number = picture.number;
        picture.whole = whole;
        auto held = std::make_unique<Picture>(std::move(picture));
        if (const auto r = VTDecompressionSessionDecodeFrame(session_.get(), sample.get(), kVTDecodeFrame_EnableAsynchronousDecompression | kVTDecodeFrame_1xRealTimePlayback, held.get(), nullptr)) {
            broken_ = true;
            return answer({.number = number, .whole = whole, .reason = why("the picture was not decoded", r)});
        }
        static_cast<void>(held.release());    // `shown` has it
    }

private:
    void let_go() {
        if (!session_) return;
        VTDecompressionSessionWaitForAsynchronousFrames(session_.get());
        VTDecompressionSessionInvalidate(session_.get());
        session_ = {};
    }

    // A session for what the sequence says of itself; the one there is stays where it says the same.
    std::expected<void, std::string> knows(std::span<const Written> parameters) {
        std::vector<const std::uint8_t*> at;
        std::vector<std::size_t>         sizes;
        for (const auto& p : parameters) at.push_back(reinterpret_cast<const std::uint8_t*>(p.bytes.data())), sizes.push_back(p.bytes.size());
        Ref<CMVideoFormatDescriptionRef> format;
        const auto r = newer_ ? CMVideoFormatDescriptionCreateFromHEVCParameterSets(nullptr, at.size(), at.data(), sizes.data(), 4, nullptr, format.into())
                              : CMVideoFormatDescriptionCreateFromH264ParameterSets(nullptr, at.size(), at.data(), sizes.data(), 4, format.into());
        if (r != 0) return std::unexpected(why("the sequence is not one", r));
        if (session_ && format_ && CMFormatDescriptionEqual(format.get(), format_.get())) return {};
        if (const auto size = CMVideoFormatDescriptionGetDimensions(format.get()); size.width != static_cast<int>(as_.width) || size.height != static_cast<int>(as_.height))
            return std::unexpected(std::format("the picture is {} by {}", size.width, size.height));
        let_go();
        format_ = std::move(format);
        const auto only = dictionary({{kVTVideoDecoderSpecification_RequireHardwareAcceleratedVideoDecoder, kCFBooleanTrue}});
        const auto pixels = number(std::int64_t{pixels_of(as_.kind)});
        const auto surface = dictionary({});
        const auto wanted = dictionary({{kCVPixelBufferPixelFormatTypeKey, pixels.get()}, {kCVPixelBufferIOSurfacePropertiesKey, surface.get()}});
        const VTDecompressionOutputCallbackRecord back{&Decoder::decoded, this};
        if (const auto s = VTDecompressionSessionCreate(nullptr, format_.get(), only.get(), wanted.get(), &back, session_.into())) return std::unexpected(why("the hardware does not decode it", s));
        VTSessionSetProperty(session_.get(), kVTDecompressionPropertyKey_RealTime, kCFBooleanTrue);
        // The pixels are the sequence's: they are not changed for a screen, which whoever shows them knows.
        const auto as_they_are = dictionary({{kVTPixelTransferPropertyKey_DestinationColorPrimaries, kCVImageBufferColorPrimaries_ITU_R_709_2}, {kVTPixelTransferPropertyKey_DestinationTransferFunction, kCVImageBufferTransferFunction_ITU_R_709_2}});
        VTSessionSetProperty(session_.get(), kVTDecompressionPropertyKey_PixelTransferProperties, as_they_are.get());
        return {};
    }

    static void decoded(void* self, void* frame, OSStatus status, VTDecodeInfoFlags flags, CVImageBufferRef image, CMTime, CMTime) {
        static_cast<Decoder*>(self)->shown(std::unique_ptr<Picture>{static_cast<Picture*>(frame)}, status, flags, image);
    }
    void shown(std::unique_ptr<Picture> picture, OSStatus status, VTDecodeInfoFlags flags, CVImageBufferRef image) {
        Answer out{.number = picture->number, .whole = picture->whole};
        if (status != 0 || (flags & kVTDecodeInfo_FrameDropped) != 0 || !image) broken_ = true, out.reason = why("the picture was not decoded", status);
        else if (CVPixelBufferGetWidth(image) != as_.width || CVPixelBufferGetHeight(image) != as_.height) broken_ = true, out.reason = "the picture is of another size";
        else {
            CVPixelBufferLockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
            copy({static_cast<const std::byte*>(CVPixelBufferGetBaseAddress(image)), CVPixelBufferGetBytesPerRow(image), picture->pixels.data(), picture->stride, std::size_t{as_.width} * 4, as_.height});
            CVPixelBufferUnlockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
        }
        answer(std::move(out));
    }

    Open                                 as_;
    bool                                 newer_;
    std::atomic<bool>                    broken_ { true };
    Ref<CMVideoFormatDescriptionRef>     format_;
    Ref<VTDecompressionSessionRef>       session_;
};

class Hardware final : public Backend {
public:
    std::vector<Codec> codecs() override {
        Codec one{.device = {.kind = Kind::Codec, .id = "videotoolbox", .name = "VideoToolbox", .vendor = "apple", .traits = {{"builtin", "1"}}}};
        for (const auto& form : kForms) {
            for (const auto way : {Way::encodes, Way::decodes}) {
                if (way == Way::decodes && !VTIsHardwareDecodeSupported(form.type)) continue;
                one.can.push_back({.form = std::string{form.name}, .way = way, .kinds = form.kinds, .width = form.width, .height = form.height, .hardware = true});
            }
        }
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

std::expected<std::unique_ptr<Backend>, std::string> hardware() { return std::make_unique<Hardware>(); }

}  // namespace openhal::codec
