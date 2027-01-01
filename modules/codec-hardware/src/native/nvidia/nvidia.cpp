// NVENC: pictures go into the card's memory by themselves, and its units change their pixels into planes.
module;
#include <ffnvcodec/dynlink_cuda.h>
#include <ffnvcodec/nvEncodeAPI.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif
module openhal.codec.nvidia;

import std;

namespace openhal::codec {

namespace {

struct Failed : std::runtime_error { using std::runtime_error::runtime_error; };
void check(CUresult r, std::string_view what) {
    if (r != CUDA_SUCCESS) throw Failed{std::format("{} (CUDA says {})", what, static_cast<int>(r))};
}
void check(NVENCSTATUS r, std::string_view what) {
    if (r != NV_ENC_SUCCESS) throw Failed{std::format("{} (NVENC says {})", what, static_cast<int>(r))};
}

// What the driver brought, looked for once. It stays: the driver does not bear to be let go and taken again.
struct Driver {
    tcuInit*               init { nullptr };
    tcuDeviceGetCount*     count { nullptr };
    tcuDeviceGet*          get { nullptr };
    tcuDeviceGetName*      name { nullptr };
    tcuCtxCreate_v2*       begin { nullptr };
    tcuCtxDestroy_v2*      end { nullptr };
    tcuCtxPushCurrent_v2*  enter { nullptr };
    tcuCtxPopCurrent_v2*   leave { nullptr };
    tcuMemAllocPitch_v2*   allocate { nullptr };
    tcuMemFree_v2*         free { nullptr };
    tcuMemcpy2D_v2*        copy { nullptr };
    CUresult (CUDAAPI* keep)(void*, std::size_t, unsigned) { nullptr };    // a program's memory, read by the card itself
    CUresult (CUDAAPI* let)(void*) { nullptr };
    NV_ENCODE_API_FUNCTION_LIST codes {};

    static const std::expected<Driver, std::string>& here() {
        static const auto found = look();
        return found;
    }

private:
    static void* library(const char* name) {
#ifdef _WIN32
        return reinterpret_cast<void*>(LoadLibraryExA(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
#else
        return dlopen(name, RTLD_NOW | RTLD_LOCAL);
#endif
    }
    static void* named(void* library, const char* name) {
#ifdef _WIN32
        return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(library), name));
#else
        return dlsym(library, name);
#endif
    }
    static std::expected<Driver, std::string> look() {
#ifdef _WIN32
        auto* const cuda = library("nvcuda.dll");
        auto* const encode = library("nvEncodeAPI64.dll");
#else
        auto* const cuda = library("libcuda.so.1");
        auto* const encode = library("libnvidia-encode.so.1");
#endif
        if (!cuda || !encode) return std::unexpected("there is no driver of NVIDIA's");
        Driver d;
        bool all = true;
        const auto take = [&](void* from, auto& into, const char* name) { into = reinterpret_cast<std::remove_reference_t<decltype(into)>>(named(from, name)), all &= into != nullptr; };
        take(cuda, d.init, "cuInit"), take(cuda, d.count, "cuDeviceGetCount"), take(cuda, d.get, "cuDeviceGet"), take(cuda, d.name, "cuDeviceGetName");
        take(cuda, d.begin, "cuCtxCreate_v2"), take(cuda, d.end, "cuCtxDestroy_v2"), take(cuda, d.enter, "cuCtxPushCurrent_v2"), take(cuda, d.leave, "cuCtxPopCurrent_v2");
        take(cuda, d.allocate, "cuMemAllocPitch_v2"), take(cuda, d.free, "cuMemFree_v2"), take(cuda, d.copy, "cuMemcpy2D_v2"), take(cuda, d.keep, "cuMemHostRegister_v2"), take(cuda, d.let, "cuMemHostUnregister");
        NVENCSTATUS(NVENCAPI * most)(std::uint32_t*) = nullptr;
        NVENCSTATUS(NVENCAPI * make)(NV_ENCODE_API_FUNCTION_LIST*) = nullptr;
        take(encode, most, "NvEncodeAPIGetMaxSupportedVersion"), take(encode, make, "NvEncodeAPICreateInstance");
        if (!all) return std::unexpected("NVIDIA's driver here is not one that is known");
        std::uint32_t version = 0;
        d.codes.version = NV_ENCODE_API_FUNCTION_LIST_VER;
        if (most(&version) != NV_ENC_SUCCESS || version < (NVENCAPI_MAJOR_VERSION << 4 | NVENCAPI_MINOR_VERSION) || make(&d.codes) != NV_ENC_SUCCESS) return std::unexpected("NVIDIA's driver here is too old to encode for it");
        if (const auto r = d.init(0); r != CUDA_SUCCESS) return std::unexpected(std::format("NVIDIA's card cannot be used (CUDA says {})", static_cast<int>(r)));
        return d;
    }
};

// A card as one program uses it.
class Card {
public:
    explicit Card(const Driver& driver, int number) : does{driver} {
        CUdevice device;
        check(does.get(&device, number), "the card is not there");
        check(does.begin(&context_, 4 /* whoever waits sleeps */, device), "the card cannot be used");
        CUcontext own;
        does.leave(&own);
    }
    ~Card() { does.end(context_); }
    Card(const Card&) = delete;
    Card& operator=(const Card&) = delete;
    // The card is this thread's for as long as this is there.
    class Used {
    public:
        explicit Used(const Card& card) : card_{card} { check(card.does.enter(card.context_), "the card cannot be used"); }
        ~Used() {
            CUcontext own;
            card_.does.leave(&own);
        }
        Used(const Used&) = delete;
        Used& operator=(const Used&) = delete;

    private:
        const Card& card_;
    };
    CUcontext context() const { return context_; }
    const Driver& does;

private:
    CUcontext context_ {};
};

constexpr std::uint32_t kUnderWay = 4, kKept = 5;

class Encoder final : public InTurn {
public:
    Encoder(std::shared_ptr<Card> card, const Open& as, Answers answers) : InTurn{std::move(answers)}, card_{std::move(card)}, does_{card_->does.codes}, as_{as}, pace_{as.pace} {
        const Card::Used used{*card_};
        NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS open{.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER, .deviceType = NV_ENC_DEVICE_TYPE_CUDA, .device = card_->context(), .apiVersion = NVENCAPI_VERSION};
        check(does_.nvEncOpenEncodeSessionEx(&open, &session_), "the card encodes no more sequences");
        try {
            begins();
        } catch (const Failed&) {
            ends();
            throw;
        }
        answers_ = std::jthread{[this] { tells(); }};
        begin();
    }
    ~Encoder() override {
        end();
        {
            const std::scoped_lock held{mutex_};
            leaves_ = true;
        }
        changed_.notify_all();
        answers_.join();
        try {
            const Card::Used used{*card_};
            ends();
        } catch (const Failed&) {}
    }

protected:
    void one(Picture picture) override {
        {
            std::unique_lock held{mutex_};
            changed_.wait(held, [&] { return count_ - told_ < kUnderWay; });
        }
        auto& step = steps_[count_ % kUnderWay];
        const auto number = picture.number;
        try {
            const Card::Used used{*card_};
            keeps(picture);
            const CUDA_MEMCPY2D across{.srcMemoryType = CU_MEMORYTYPE_HOST, .srcHost = picture.pixels.data(), .srcPitch = picture.stride, .dstMemoryType = CU_MEMORYTYPE_DEVICE, .dstDevice = step.pixels, .dstPitch = step.stride,
                                       .WidthInBytes = std::size_t{as_.width} * 4, .Height = as_.height};
            check(card_->does.copy(&across), "the picture does not come to the card");
            picture.read();
            NV_ENC_MAP_INPUT_RESOURCE map{.version = NV_ENC_MAP_INPUT_RESOURCE_VER, .registeredResource = step.known};
            check(does_.nvEncMapInputResource(session_, &map), "the card does not take the picture");
            const bool whole = picture.whole || next_whole_.exchange(false);
            NV_ENC_PIC_PARAMS how{};
            how.version = NV_ENC_PIC_PARAMS_VER;
            how.inputWidth = as_.width, how.inputHeight = as_.height, how.inputPitch = static_cast<std::uint32_t>(step.stride);
            how.encodePicFlags = whole ? NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS : 0;
            how.inputTimeStamp = number, how.inputBuffer = map.mappedResource, how.outputBitstream = step.bits, how.bufferFmt = map.mappedBufferFmt, how.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
            if (const auto r = does_.nvEncEncodePicture(session_, &how); r != NV_ENC_SUCCESS) {
                does_.nvEncUnmapInputResource(session_, map.mappedResource);
                check(r, "the picture was not encoded");
            }
            if (whole) given_.clear();
            given_.push_back(number);
            if (given_.size() > kKept) given_.erase(given_.begin());
            step.mapped = map.mappedResource, step.given = std::move(picture);
            {
                const std::scoped_lock held{mutex_};
                ++count_;
            }
            changed_.notify_all();
        } catch (const Failed& failed) {
            next_whole_ = true;
            {
                std::unique_lock held{mutex_};
                changed_.wait(held, [&] { return count_ == told_; });    // what was under way is answered first
            }
            answer({.number = number, .reason = failed.what()});
        }
    }
    void paced(const Pace& pace) override {
        pace_ = pace;
        rates();
        NV_ENC_RECONFIGURE_PARAMS how{.version = NV_ENC_RECONFIGURE_PARAMS_VER, .reInitEncodeParams = all_};
        if (const Card::Used used{*card_}; does_.nvEncReconfigureEncoder(session_, &how) != NV_ENC_SUCCESS) next_whole_ = true;
    }
    // None refers to what a receiver did not get, from the next on.
    void had(std::uint64_t number) override {
        if (given_.empty() || number < given_.front()) return void(next_whole_ = true);
        for (; !given_.empty() && given_.back() > number; given_.pop_back())
            if (does_.nvEncInvalidateRefFrames(session_, given_.back()) != NV_ENC_SUCCESS) next_whole_ = true;
    }

private:
    struct Step {
        CUdeviceptr           pixels {};
        std::size_t           stride { 0 };
        NV_ENC_REGISTERED_PTR known {};
        NV_ENC_OUTPUT_PTR     bits {};
        NV_ENC_INPUT_PTR      mapped {};
        Picture               given;
    };

    void rates() {
        auto& r = config_.rcParams;
        const auto quality = static_cast<std::uint32_t>(51 - pace_.quality * 41 / 100);
        all_.frameRateNum = pace_.rate, all_.frameRateDen = 1000;
        r.constQP = r.minQP = {quality, quality, quality};
        if (pace_.bits == 0) return void(r.rateControlMode = NV_ENC_PARAMS_RC_CONSTQP);
        r.rateControlMode = NV_ENC_PARAMS_RC_CBR, r.enableMinQP = 1;
        r.averageBitRate  = r.maxBitRate = static_cast<std::uint32_t>(std::min<std::uint64_t>(pace_.bits, 800'000'000));
        // Two pictures' share, so that none holds up what comes after it for longer.
        r.vbvBufferSize = r.vbvInitialDelay = static_cast<std::uint32_t>(std::uint64_t{r.averageBitRate} * 2000 / pace_.rate);
        r.lowDelayKeyFrameScale = 1;
    }

    void begins() {
        const bool deep = as_.kind == kind::deep || as_.kind == kind::deep_full, halved = as_.kind == kind::halved || as_.kind == kind::deep;
        NV_ENC_PRESET_CONFIG preset{.version = NV_ENC_PRESET_CONFIG_VER, .presetCfg = {.version = NV_ENC_CONFIG_VER}};
        check(does_.nvEncGetEncodePresetConfigEx(session_, NV_ENC_CODEC_HEVC_GUID, NV_ENC_PRESET_P1_GUID, NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY, &preset), "the card has no settings for it");
        config_ = preset.presetCfg;
        config_.profileGUID = halved ? (deep ? NV_ENC_HEVC_PROFILE_MAIN10_GUID : NV_ENC_HEVC_PROFILE_MAIN_GUID) : NV_ENC_HEVC_PROFILE_FREXT_GUID;
        config_.gopLength = NVENC_INFINITE_GOPLENGTH, config_.frameIntervalP = 1;
        config_.rcParams.multiPass = NV_ENC_MULTI_PASS_DISABLED, config_.rcParams.enableAQ = 0, config_.rcParams.enableLookahead = 0, config_.rcParams.zeroReorderDelay = 1;
        auto& h = config_.encodeCodecConfig.hevcConfig;
        h.idrPeriod = NVENC_INFINITE_GOPLENGTH, h.repeatSPSPPS = 0, h.chromaFormatIDC = halved ? 1 : 3, h.pixelBitDepthMinus8 = deep ? 2 : 0;
        h.maxNumRefFramesInDPB = kKept, h.tier = NV_ENC_TIER_HEVC_HIGH, h.level = NV_ENC_LEVEL_AUTOSELECT;
        auto& v = h.hevcVUIParameters;
        v.videoSignalTypePresentFlag = v.colourDescriptionPresentFlag = 1;
        v.videoFormat = NV_ENC_VUI_VIDEO_FORMAT_UNSPECIFIED, v.videoFullRangeFlag = 0;
        v.colourPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709, v.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709, v.colourMatrix = NV_ENC_VUI_MATRIX_COEFFS_BT709;
        all_.version = NV_ENC_INITIALIZE_PARAMS_VER;
        all_.encodeGUID = NV_ENC_CODEC_HEVC_GUID, all_.presetGUID = NV_ENC_PRESET_P1_GUID, all_.tuningInfo = NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;
        all_.encodeWidth = all_.darWidth = all_.maxEncodeWidth = as_.width, all_.encodeHeight = all_.darHeight = all_.maxEncodeHeight = as_.height;
        all_.enablePTD = 1, all_.encodeConfig = &config_;
        rates();
        check(does_.nvEncInitializeEncoder(session_, &all_), "the card encodes no such pictures");
        for (auto& s : steps_) {
            check(card_->does.allocate(&s.pixels, &s.stride, std::size_t{as_.width} * 4, as_.height, 16), "the card has no memory left");
            NV_ENC_REGISTER_RESOURCE known{.version = NV_ENC_REGISTER_RESOURCE_VER, .resourceType = NV_ENC_INPUT_RESOURCE_TYPE_CUDADEVICEPTR, .width = as_.width, .height = as_.height, .pitch = static_cast<std::uint32_t>(s.stride),
                                           .resourceToRegister = reinterpret_cast<void*>(s.pixels), .bufferFormat = deep ? NV_ENC_BUFFER_FORMAT_ARGB10 : NV_ENC_BUFFER_FORMAT_ARGB, .bufferUsage = NV_ENC_INPUT_IMAGE};
            check(does_.nvEncRegisterResource(session_, &known), "the card does not take its own memory");
            s.known = known.registeredResource;
            NV_ENC_CREATE_BITSTREAM_BUFFER bits{.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER};
            check(does_.nvEncCreateBitstreamBuffer(session_, &bits), "the card has no memory left");
            s.bits = bits.bitstreamBuffer;
        }
    }
    void ends() {
        for (auto& s : steps_) {
            if (s.bits) does_.nvEncDestroyBitstreamBuffer(session_, s.bits);
            if (s.known) does_.nvEncUnregisterResource(session_, s.known);
            if (s.pixels) card_->does.free(s.pixels);
        }
        does_.nvEncDestroyEncoder(session_);
        for (const auto& k : kept_) card_->does.let(k.from);
    }

    // The memory a picture lies in is read by the card itself from now on, which is twice as fast. Where the system does not let it, it is copied as any.
    void keeps(const Picture& picture) {
        constexpr std::uintptr_t kPage = 4096;
        const auto first = reinterpret_cast<std::uintptr_t>(picture.pixels.data()), from = first / kPage * kPage;
        const auto bytes = (first + picture.pixels.size() + kPage - 1) / kPage * kPage - from;
        auto* const at = reinterpret_cast<void*>(from);
        if (kept_.size() >= 16 || std::ranges::any_of(kept_, [&](const Kept& k) { return k.from == at && k.bytes >= bytes; })) return;
        if (card_->does.keep(at, bytes, 0) == CUDA_SUCCESS) kept_.push_back({at, bytes, picture.holds});
    }

    // On a thread of its own: each as soon as it is there.
    void tells() {
        while (true) {
            {
                std::unique_lock held{mutex_};
                changed_.wait(held, [&] { return count_ != told_ || leaves_; });
                if (count_ == told_) return;
            }
            auto&      step  = steps_[told_ % kUnderWay];
            const auto given = std::move(step.given);
            Answer     out{.number = given.number};
            NV_ENC_LOCK_BITSTREAM bits{.version = NV_ENC_LOCK_BITSTREAM_VER, .outputBitstream = step.bits};
            if (const auto r = does_.nvEncLockBitstream(session_, &bits); r != NV_ENC_SUCCESS) out.reason = std::format("the picture was not encoded (NVENC says {})", static_cast<int>(r));
            else {
                out.whole = bits.pictureType == NV_ENC_PIC_TYPE_IDR;
                if (bits.bitstreamSizeInBytes > given.bytes.size()) out.reason = std::format("{} bytes do not hold the picture", given.bytes.size());
                else std::memcpy(given.bytes.data(), bits.bitstreamBufferPtr, out.bytes = bits.bitstreamSizeInBytes);
                does_.nvEncUnlockBitstream(session_, step.bits);
            }
            does_.nvEncUnmapInputResource(session_, step.mapped);
            if (!out.reason.empty()) next_whole_ = true;
            answer(std::move(out));
            {
                const std::scoped_lock held{mutex_};
                ++told_;
            }
            changed_.notify_all();
        }
    }

    struct Kept { void* from; std::size_t bytes; std::shared_ptr<const void> holds; };

    std::shared_ptr<Card>              card_;
    const NV_ENCODE_API_FUNCTION_LIST& does_;
    Open                               as_;
    Pace                               pace_;
    void*                              session_ { nullptr };
    NV_ENC_CONFIG                      config_ {};
    NV_ENC_INITIALIZE_PARAMS           all_ {};
    std::array<Step, kUnderWay>        steps_;
    std::vector<Kept>                  kept_;
    std::vector<std::uint64_t>         given_;           // those the card may still refer to
    std::atomic<bool>                  next_whole_ { true };
    std::mutex                         mutex_;
    std::condition_variable            changed_;
    std::uint64_t                      count_ { 0 }, told_ { 0 };
    bool                               leaves_ { false };
    std::jthread                       answers_;
};

class Nvidia final : public Backend {
public:
    explicit Nvidia(const Driver& driver) : driver_{driver} {}
    std::vector<Codec> codecs() override {
        std::vector<Codec> out;
        int count = 0;
        driver_.count(&count);
        for (int i = 0; i < count; ++i) {
            CUdevice device;
            std::array<char, 128> name {};
            if (driver_.get(&device, i) != CUDA_SUCCESS || driver_.name(name.data(), static_cast<int>(name.size()) - 1, device) != CUDA_SUCCESS) continue;
            if (const auto can = asks(i); can.kinds != 0) out.push_back({.device = {.kind = Kind::Codec, .id = std::format("nvenc-{}", i), .name = name.data(), .vendor = "nvidia"}, .can = {can}});
        }
        return out;
    }
    std::expected<std::unique_ptr<Coder>, std::string> open(const std::string& of, const Open& as, Answers answers) override {
        try {
            return std::make_unique<Encoder>(card(std::stoi(of.substr(std::string_view{"nvenc-"}.size()))), as, std::move(answers));
        } catch (const Failed& failed) {
            return std::unexpected(failed.what());
        }
    }

private:
    std::shared_ptr<Card> card(int number) {
        auto& one = cards_[number];
        if (!one) one = std::make_shared<Card>(driver_, number);
        return one;
    }
    Can asks(int number) {
        Can out{.form = std::string{form::hevc}, .way = Way::encodes, .kinds = 0, .hardware = true};
        try {
            const auto one = card(number);
            const Card::Used used{*one};
            const auto& does = driver_.codes;
            void* session = nullptr;
            NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS open{.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER, .deviceType = NV_ENC_DEVICE_TYPE_CUDA, .device = one->context(), .apiVersion = NVENCAPI_VERSION};
            if (does.nvEncOpenEncodeSessionEx(&open, &session) != NV_ENC_SUCCESS) return out;
            const auto most = [&](NV_ENC_CAPS what) {
                NV_ENC_CAPS_PARAM ask{.version = NV_ENC_CAPS_PARAM_VER, .capsToQuery = what};
                int v = 0;
                return does.nvEncGetEncodeCaps(session, NV_ENC_CODEC_HEVC_GUID, &ask, &v) == NV_ENC_SUCCESS ? v : 0;
            };
            out.width = static_cast<std::uint32_t>(most(NV_ENC_CAPS_WIDTH_MAX)), out.height = static_cast<std::uint32_t>(most(NV_ENC_CAPS_HEIGHT_MAX));
            const bool deep = most(NV_ENC_CAPS_SUPPORT_10BIT_ENCODE) != 0, full = most(NV_ENC_CAPS_SUPPORT_YUV444_ENCODE) != 0;
            if (out.width != 0 && most(NV_ENC_CAPS_SUPPORT_REF_PIC_INVALIDATION) != 0) out.kinds = kind::halved | (full ? kind::full : 0) | (deep ? kind::deep : 0) | (deep && full ? kind::deep_full : 0);
            does.nvEncDestroyEncoder(session);
        } catch (const Failed&) {}
        return out;
    }

    const Driver&                        driver_;
    std::map<int, std::shared_ptr<Card>> cards_;
};

}  // namespace

std::expected<std::unique_ptr<Backend>, std::string> by_nvidia() {
    const auto& driver = Driver::here();
    if (!driver) return std::unexpected(driver.error());
    return std::make_unique<Nvidia>(*driver);
}

}  // namespace openhal::codec
