// Sound of a Linux system that has nobody who serves it, as a machine's: the kernel's own devices, by the calls of its sound
// layer alone. Such a device is one program's at a time, so this one's streams on it are mixed here.
module;
#ifdef __linux__
#include <cerrno>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <poll.h>
#include <sound/asound.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

module openhal.audio.native;

import std;
import openhal.audio.mix;
import openhal.audio.needs;

namespace openhal::audio {

#ifdef __linux__

namespace {

class Descriptor {
public:
    explicit Descriptor(int fd) : fd_{fd} {}
    Descriptor(Descriptor&& o) noexcept : fd_{std::exchange(o.fd_, -1)} {}
    Descriptor& operator=(Descriptor&& o) noexcept { return std::swap(fd_, o.fd_), *this; }
    ~Descriptor() { if (fd_ >= 0) ::close(fd_); }
    explicit operator bool() const { return fd_ >= 0; }
    // 0, or why not.
    int asks(unsigned long request, void* about) const {
        int r;
        do r = ::ioctl(fd_, request, about); while (r < 0 && errno == EINTR);
        return r < 0 ? errno : 0;
    }
    // Until there is room, or sound; or a while has passed.
    void waits() const {
        pollfd one{fd_, POLLIN | POLLOUT, 0};
        ::poll(&one, 1, 200);
    }

private:
    int fd_;
};

// What a stream of the kernel's may be, narrowed step by step until one form is left.
class Form {
public:
    Form() {
        std::memset(&all_, 0, sizeof all_);
        for (auto& m : all_.masks) std::ranges::fill(m.bits, ~0u);
        for (auto& i : all_.intervals) i.max = ~0u;
        all_.rmask = ~0u, all_.info = ~0u;
        only(SNDRV_PCM_HW_PARAM_ACCESS, SNDRV_PCM_ACCESS_RW_INTERLEAVED);
        only(SNDRV_PCM_HW_PARAM_SUBFORMAT, SNDRV_PCM_SUBFORMAT_STD);
    }
    void only(int what, int value) {
        auto& m = all_.masks[what - SNDRV_PCM_HW_PARAM_FIRST_MASK];
        std::ranges::fill(m.bits, 0u);
        m.bits[value / 32] = 1u << (value % 32);
    }
    void within(int what, unsigned least, unsigned most) {
        auto& i = all_.intervals[what - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];
        i = {.min = least, .max = most, .openmin = 0, .openmax = 0, .integer = 0, .empty = 0};
    }
    std::pair<unsigned, unsigned> range(int what) const {
        const auto& i = all_.intervals[what - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];
        return {i.min + i.openmin, i.max - i.openmax};
    }
    bool can(const Descriptor& device) { return all_.rmask = ~0u, device.asks(SNDRV_PCM_IOCTL_HW_REFINE, &all_) == 0; }
    int  is(const Descriptor& device) { return all_.rmask = ~0u, device.asks(SNDRV_PCM_IOCTL_HW_PARAMS, &all_); }

private:
    snd_pcm_hw_params all_;
};

struct Taken {
    Descriptor    device;
    int           format { 0 };    // the kernel's
    std::uint32_t rate { 0 }, channels { 0 }, period { 0 }, room { 0 };
    // The device tells when it has room for so many frames, or has as many.
    int tells_at(std::uint32_t frames, bool records) const {
        snd_pcm_sw_params how{};
        how.period_step = 1, how.avail_min = frames, how.xfer_align = 1;
        // It begins to play when two periods are there, and stands still when none is.
        how.start_threshold = records ? 1 : std::min(2 * period, room), how.stop_threshold = room;
        how.boundary = room;
        while (how.boundary <= std::numeric_limits<long>::max() / 2 - room) how.boundary *= 2;
        return device.asks(SNDRV_PCM_IOCTL_SW_PARAMS, &how);
    }
};

std::string node(int card, int device, bool records) { return std::format("/dev/snd/pcmC{}D{}{}", card, device, records ? 'c' : 'p'); }

// A device in the form nearest to what most sound is made in; or the error it has. `soon`: how long its first user lets frames lie there.
std::expected<Taken, int> takes(int card, int device, bool records, std::chrono::nanoseconds soon = std::chrono::milliseconds{20}) {
    // Without waiting, for it may be another's.
    Descriptor opened{::open(node(card, device, records).c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC)};
    if (!opened) return std::unexpected(errno);
    Form form;
    if (!form.can(opened)) return std::unexpected(EINVAL);
    const auto choose = [&](auto values, auto narrows) {
        for (const auto v : values) {
            auto one = form;
            narrows(one, v);
            if (one.can(opened)) {
                form = one;
                return std::optional{v};
            }
        }
        return std::optional<typename decltype(values)::value_type>{};
    };
    const auto format = choose(std::array<int, 3>{SNDRV_PCM_FORMAT_FLOAT_LE, SNDRV_PCM_FORMAT_S32_LE, SNDRV_PCM_FORMAT_S16_LE}, [](Form& f, int v) { f.only(SNDRV_PCM_HW_PARAM_FORMAT, v); });
    if (!format) return std::unexpected(EINVAL);
    const auto exact = [](int what) { return [what](Form& f, unsigned v) { f.within(what, v, v); }; };
    const auto [few, many] = form.range(SNDRV_PCM_HW_PARAM_CHANNELS);
    const auto channels = choose(std::array<unsigned, 4>{std::clamp(2u, few, many), 2, few, many}, exact(SNDRV_PCM_HW_PARAM_CHANNELS));
    const auto [slow, fast] = form.range(SNDRV_PCM_HW_PARAM_RATE);
    const auto rate = choose(std::array<unsigned, 8>{48000, 44100, 96000, 88200, 192000, 32000, slow, fast}, exact(SNDRV_PCM_HW_PARAM_RATE));
    if (!channels || !rate || *channels == 0 || *channels > 8 || *rate == 0) return std::unexpected(EINVAL);
    // Two periods are the least that can lie there, so one is half of what may: 2.5 to 10 ms, or as near as the device comes. And room for
    // half a second, or as much as it has: how much of it is used is said later, and may be said again.
    const auto half = std::clamp(static_cast<unsigned>(static_cast<std::uint64_t>(soon.count()) * *rate / 2'000'000'000), *rate / 400, *rate / 100);
    for (const auto& [least, most] : {std::pair{half, half}, {half / 2, half * 2}, {half / 4, half * 5}, {1u, *rate}})
        if (choose(std::array{0}, [&](Form& f, int) { f.within(SNDRV_PCM_HW_PARAM_PERIOD_SIZE, least, most); })) break;
    const auto room_for = [&](unsigned least, unsigned most) { return choose(std::array{0}, [&](Form& f, int) { f.within(SNDRV_PCM_HW_PARAM_BUFFER_SIZE, least, most); }).has_value(); };
    for (unsigned most = *rate / 2; most >= half * 3 && !room_for(most / 2, most); most /= 2) {}
    if (const int error = form.is(opened)) return std::unexpected(error);
    const auto period = form.range(SNDRV_PCM_HW_PARAM_PERIOD_SIZE).first, room = form.range(SNDRV_PCM_HW_PARAM_BUFFER_SIZE).first;
    if (period == 0 || period > *rate || room < 2 * period) return std::unexpected(EINVAL);
    Taken taken{std::move(opened), *format, *rate, *channels, period, room};
    if (const int error = taken.tells_at(period, records)) return std::unexpected(error);
    if (const int error = taken.device.asks(SNDRV_PCM_IOCTL_PREPARE, nullptr)) return std::unexpected(error);
    return taken;
}

// A device that is open, for as long as one of its streams is.
class Runs {
public:
    Runs(Taken taken, bool records, std::shared_ptr<Needs> needs, std::string id)
        : t_{std::move(taken)}, mixer_{std::make_shared<Mixer>(records ? Direction::input : Direction::output, t_.rate, t_.channels)}, needs_{std::move(needs)}, id_{std::move(id)} {}
    // Once its first stream is there, for what may lie here is the streams' to say.
    void runs(bool records) {
        if (!thread_.joinable()) thread_ = std::jthread{[this, records](std::stop_token over) { records ? hears(over) : plays(over); }};
    }
    const std::shared_ptr<Mixer>& mixer() const { return mixer_; }

private:
    void plays(std::stop_token over) {
        Lies                   lies{needs_, id_, t_.rate, mixer_->may_lie()};
        const Level            level{t_.period, t_.room};
        std::vector<float>     sound;
        std::vector<std::byte> frames;
        std::uint32_t          tells_at = t_.period;
        // One period of silence first, so that there is one to be played while the next is made.
        for (bool begins = true; !over.stop_requested();) {
            const auto held = level.of(lies.frames());
            if (const auto at = level.told_at(held); at != std::exchange(tells_at, at)) (void)t_.tells_at(at, false);
            const auto is    = stands();
            const auto wants = begins ? t_.period : level.wants(held, is.free);
            if (wants == 0) {
                t_.device.waits();
                continue;
            }
            if (!begins && lies.turns(mixer_->may_lie(), mixer_->there(), wants)) continue;
            sound.resize(std::size_t{wants} * t_.channels), frames.resize(sound.size() * width());
            if (begins) std::ranges::fill(sound, 0.f);
            else mixer_->play(sound, std::max(is.beyond, t_.room - is.free));    // it says nothing of the first before it plays
            written(sound, frames);
            const int error = moves(over, SNDRV_PCM_IOCTL_WRITEI_FRAMES, frames, wants);
            if (error > 0) return mixer_->fails(std::format("the sound device ended it: {}", std::strerror(error)));
            if (error < 0) lies.lacked(held);
            begins = false;
        }
    }
    void hears(std::stop_token over) {
        std::vector<float>     sound;
        std::vector<std::byte> frames;
        std::uint32_t          tells_at = t_.period;
        while (!over.stop_requested()) {
            const auto piece = std::clamp(mixer_->may_lie() / t_.period, 1u, t_.room / t_.period / 2) * t_.period;
            if (piece != std::exchange(tells_at, piece)) (void)t_.tells_at(piece, true);
            sound.resize(std::size_t{piece} * t_.channels), frames.resize(sound.size() * width());
            const int error = moves(over, SNDRV_PCM_IOCTL_READI_FRAMES, frames, piece);
            if (error > 0) return mixer_->fails(std::format("the sound device ended it: {}", std::strerror(error)));
            if (over.stop_requested()) return;
            read(frames, sound);
            mixer_->recorded(sound, stands().beyond);
        }
    }
    // All of them; 0, or -1 where it stood still meanwhile, or the error that ends it.
    int moves(const std::stop_token& over, unsigned long request, std::span<std::byte> frames, std::uint32_t count) {
        bool stood = false;
        for (snd_pcm_uframes_t done = 0; done < count && !over.stop_requested();) {
            snd_xferi part{.result = 0, .buf = frames.data() + done * t_.channels * width(), .frames = count - done};
            const int error = t_.device.asks(request, &part);
            if (error == EPIPE || error == ESTRPIPE) {
                if (t_.device.asks(SNDRV_PCM_IOCTL_PREPARE, nullptr) != 0) return error;
                stood = true;
                continue;
            }
            if (error != 0 && error != EAGAIN) return error;
            if (part.result > 0) done += static_cast<snd_pcm_uframes_t>(part.result);
            if (done < count) t_.device.waits();
        }
        return stood ? -1 : 0;
    }
    // How many frames it has room for, or has; and how many go before one that is written now is heard, or came since one was recorded: a device may
    // hold more than lies in its memory. One that stands still, or is gone, has room: what is done with it then says what it is.
    struct Stands { std::uint32_t free { 0 }, beyond { 0 }; };
    Stands stands() const {
        snd_pcm_status is{};
        if (t_.device.asks(SNDRV_PCM_IOCTL_STATUS, &is) != 0 || (is.state != SNDRV_PCM_STATE_RUNNING && is.state != SNDRV_PCM_STATE_PREPARED)) return {t_.room, 0};
        return {static_cast<std::uint32_t>(std::min<snd_pcm_uframes_t>(is.avail, t_.room)), static_cast<std::uint32_t>(std::max<snd_pcm_sframes_t>(is.delay, 0))};
    }
    std::size_t width() const { return t_.format == static_cast<int>(SNDRV_PCM_FORMAT_S16_LE) ? 2 : 4; }
    void written(std::span<const float> sound, std::span<std::byte> to) const {
        for (std::size_t i = 0; i < sound.size(); ++i) {
            const auto put = [&](auto v) { std::memcpy(&to[i * sizeof v], &v, sizeof v); };
            if (t_.format == static_cast<int>(SNDRV_PCM_FORMAT_FLOAT_LE)) put(sound[i]);
            else if (width() == 2) put(static_cast<std::int16_t>(std::lround(sound[i] * 32767.f)));
            else put(static_cast<std::int32_t>(std::llround(double{sound[i]} * 2147483647.)));
        }
    }
    void read(std::span<const std::byte> from, std::span<float> sound) const {
        for (std::size_t i = 0; i < from.size() / width(); ++i) {
            const auto got = [&]<class T>(T v) { return std::memcpy(&v, &from[i * sizeof v], sizeof v), v; };
            if (t_.format == static_cast<int>(SNDRV_PCM_FORMAT_FLOAT_LE)) sound[i] = got(float{});
            else if (width() == 2) sound[i] = static_cast<float>(got(std::int16_t{})) / 32768.f;
            else sound[i] = static_cast<float>(double(got(std::int32_t{})) / 2147483648.);
        }
    }

    Taken                  t_;
    std::shared_ptr<Mixer> mixer_;
    std::shared_ptr<Needs> needs_;
    std::string            id_;
    std::jthread           thread_;
};

class Alsa final : public Backend {
public:
    std::vector<std::string> parts() const override { return {std::string(part::play), std::string(part::record), std::string(part::latency)}; }

    std::vector<Heard_at> endpoints() override {
        std::vector<Heard_at> out;
        std::map<std::string, Place> places;
        for (int card = 0; card < 32; ++card) {
            const Descriptor control{::open(std::format("/dev/snd/controlC{}", card).c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC)};
            snd_ctl_card_info about{};
            if (!control || control.asks(SNDRV_CTL_IOCTL_CARD_INFO, &about) != 0) continue;
            for (int device = -1; control.asks(SNDRV_CTL_IOCTL_PCM_NEXT_DEVICE, &device) == 0 && device >= 0;)
                for (const bool records : {false, true}) {
                    snd_pcm_info info{};
                    info.device = static_cast<unsigned>(device), info.stream = records ? SNDRV_PCM_STREAM_CAPTURE : SNDRV_PCM_STREAM_PLAYBACK;
                    if (control.asks(SNDRV_CTL_IOCTL_PCM_INFO, &info) != 0 || ::access(node(card, device, records).c_str(), R_OK | W_OK) != 0) continue;
                    const auto id = std::format("{}:{}:{}", text(about.id), device, records ? "in" : "out");
                    // Its form is asked of it once, where it is nobody's just then.
                    const auto known = places_.find(id);
                    Place place{card, device, records, 48000, 2};
                    if (known != places_.end()) place = known->second, place.card = card;
                    else if (const auto taken = takes(card, device, records)) place.rate = taken->rate, place.channels = taken->channels;
                    places.emplace(id, place);
                    const auto name = text(info.name).empty() ? text(about.name) : std::format("{}, {}", text(about.name), text(info.name));
                    const bool first = std::ranges::none_of(out, [&](const Heard_at& e) { return (e.device.kind == Kind::AudioInput) == records; });
                    out.push_back({{.kind = records ? Kind::AudioInput : Kind::AudioOutput, .id = id, .name = name}, first, place.rate, place.channels});
                    if (first) defaults_[records] = id;
                }
        }
        places_ = std::move(places);
        return out;
    }

    std::expected<std::shared_ptr<void>, std::string> open(Direction direction, const Format& format, const std::string& endpoint, std::shared_ptr<Moves> moves) override {
        const auto id = endpoint.empty() ? defaults_[direction == Direction::input] : endpoint;
        const auto at = places_.find(id);
        if (at == places_.end()) return std::unexpected("there is no such endpoint");
        auto runs = runs_[id].lock();
        if (!runs || runs->mixer()->failed()) {
            auto taken = takes(at->second.card, at->second.device, at->second.records, std::chrono::nanoseconds{std::uint64_t{moves->may_lie()} * 1'000'000'000 / format.rate});
            if (!taken) return std::unexpected(taken.error() == EBUSY ? "another program has the sound device" : std::format("the sound device cannot be opened: {}", std::strerror(taken.error())));
            runs_[id] = runs = std::make_shared<Runs>(*std::move(taken), at->second.records, needs_, id);
        }
        // The stream goes before the device it is on.
        struct On { std::shared_ptr<Runs> runs; std::shared_ptr<void> voice; };
        auto on = std::make_shared<On>(runs, Mixer::add(runs->mixer(), format, std::move(moves)));
        runs->runs(at->second.records);
        return on;
    }

private:
    struct Place { int card { 0 }, device { 0 }; bool records { false }; std::uint32_t rate { 0 }, channels { 0 }; };
    static std::string text(std::span<const unsigned char> raw) {
        const auto* const s = reinterpret_cast<const char*>(raw.data());
        return {s, ::strnlen(s, raw.size())};
    }
    std::map<std::string, Place>               places_;
    std::map<std::string, std::weak_ptr<Runs>> runs_;
    std::array<std::string, 2>                 defaults_;
    std::shared_ptr<Needs>                     needs_ { std::make_shared<Needs>(Needs::users()) };
};

}  // namespace

// The directory is there where the kernel could have sound; a card, where it does.
std::unique_ptr<Backend> by_devices() {
    std::error_code none;
    for (const auto& one : std::filesystem::directory_iterator{"/dev/snd", none})
        if (one.path().filename().string().starts_with("controlC")) return std::make_unique<Alsa>();
    return nullptr;
}

#else

std::unique_ptr<Backend> by_devices() { return nullptr; }

#endif

}  // namespace openhal::audio
