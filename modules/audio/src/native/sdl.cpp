// Sound by SDL: Core Audio and WASAPI from one source. SDL converts what a stream has to what an endpoint takes, and moves a
// stream on the default endpoint with it.
module;
#define SDL_MAIN_HANDLED 1
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

module openhal.audio.system;

import std;

namespace openhal::audio {

namespace {

std::string why() {
    const std::string_view said = SDL_GetError();
    return said.empty() ? "SDL says no reason" : std::string(said);
}

struct Line {
    SDL_AudioStream*       stream { nullptr };
    std::shared_ptr<Moves> moves;
    SDL_AudioDeviceID      on { 0 };                // 0: the default one
    std::uint32_t          frame { 4 }, period { 0 };
    std::vector<std::byte> piece;
    Line() = default;
    Line(const Line&) = delete;
    Line& operator=(const Line&) = delete;
    ~Line() { SDL_DestroyAudioStream(stream); }     // nobody is called after it

    static void SDLCALL plays(void* self, SDL_AudioStream* stream, int more, int) {
        auto& line = *static_cast<Line*>(self);
        const auto frames = static_cast<std::uint32_t>((more + static_cast<int>(line.frame) - 1) / static_cast<int>(line.frame));
        if (more <= 0) return;
        line.piece.resize(std::size_t{frames} * line.frame);
        const auto queued = static_cast<std::uint32_t>(std::max(SDL_GetAudioStreamQueued(stream), 0)) / line.frame;
        line.moves->play(line.piece, queued + line.period);
        SDL_PutAudioStreamData(stream, line.piece.data(), static_cast<int>(line.piece.size()));
    }
    static void SDLCALL records(void* self, SDL_AudioStream* stream, int, int) {
        auto& line = *static_cast<Line*>(self);
        for (int there; (there = SDL_GetAudioStreamAvailable(stream) / static_cast<int>(line.frame) * static_cast<int>(line.frame)) > 0;) {
            line.piece.resize(static_cast<std::size_t>(there));
            const int got = SDL_GetAudioStreamData(stream, line.piece.data(), there);
            if (got <= 0) return;
            line.moves->recorded(std::span(line.piece).first(static_cast<std::size_t>(got)), line.period);
        }
    }
};

class Sdl final : public Backend {
public:
    ~Sdl() override { SDL_QuitSubSystem(SDL_INIT_AUDIO); }

    std::vector<std::string> parts() const override { return {std::string(part::play), std::string(part::record), std::string(part::latency)}; }

    std::vector<Heard_at> endpoints() override {
        std::vector<Heard_at> out;
        known_.clear();
        for (const bool records : {false, true}) {
            const auto        whichever = records ? SDL_AUDIO_DEVICE_DEFAULT_RECORDING : SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
            const char* const said      = SDL_GetAudioDeviceName(whichever);
            const std::string first     = said ? said : "";
            bool              told      = false;
            int               count     = 0;
            const std::unique_ptr<SDL_AudioDeviceID, decltype([](SDL_AudioDeviceID* p) { SDL_free(p); })> all{
                records ? SDL_GetAudioRecordingDevices(&count) : SDL_GetAudioPlaybackDevices(&count)};
            std::map<std::string, int> same;
            for (int i = 0; all && i < count; ++i) {
                const auto        device = all.get()[i];
                const char* const text   = SDL_GetAudioDeviceName(device);
                const std::string name   = text && *text ? text : records ? "microphone" : "speaker";
                SDL_AudioSpec     spec{};
                if (!SDL_GetAudioDeviceFormat(device, &spec, nullptr)) continue;
                // SDL has a number that is another each time: an endpoint is known by its name, and the second of a name by that.
                const auto nth = ++same[name];
                Heard_at at{{.kind = records ? Kind::AudioInput : Kind::AudioOutput, .id = std::format("{}:{}{}", records ? "in" : "out", name, nth > 1 ? std::format("#{}", nth) : ""), .name = name},
                            !told && name == first, static_cast<std::uint32_t>(spec.freq), static_cast<std::uint32_t>(spec.channels)};
                told |= at.is_default;
                known_.emplace(at.device.id, device);
                out.push_back(std::move(at));
            }
        }
        // SDL says of a stream whose endpoint was taken away that it plays on.
        std::erase_if(lines_, [&](const std::weak_ptr<Line>& weak) {
            const auto line = weak.lock();
            if (!line) return true;
            if (line->on == 0 || std::ranges::contains(known_ | std::views::values, line->on)) return false;
            line->moves->fails("the endpoint was taken away");
            return true;
        });
        return out;
    }

    std::expected<std::shared_ptr<void>, std::string> open(Direction direction, const Format& format, const std::string& endpoint, std::shared_ptr<Moves> moves) override {
        const bool out  = direction == Direction::output;
        const auto line = std::make_shared<Line>();
        if (!endpoint.empty()) {
            const auto at = known_.find(endpoint);
            if (at == known_.end()) return std::unexpected("the endpoint is not there");
            line->on = at->second;
        }
        const auto          device = line->on ? line->on : out ? SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK : SDL_AUDIO_DEVICE_DEFAULT_RECORDING;
        const SDL_AudioSpec spec{format.sample == Sample::float32 ? SDL_AUDIO_F32LE : SDL_AUDIO_S16LE, static_cast<int>(format.channels), static_cast<int>(format.rate)};
        // What the device takes at once, as its first user would have it: no more than 20 ms, for it takes that whether it is there or not. Whoever comes while
        // it is open, or says something else meanwhile, has it as it is, and `delay` says so.
        SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, std::to_string(std::clamp(moves->may_lie(), format.rate / 400, format.rate / 50)).c_str());
        line->moves  = std::move(moves);
        line->frame  = static_cast<std::uint32_t>(format.frame_bytes());
        line->stream = SDL_OpenAudioDeviceStream(device, &spec, out ? &Line::plays : &Line::records, line.get());
        if (!line->stream) return std::unexpected(why());
        SDL_AudioSpec own{};
        int           frames = 0;
        if (SDL_GetAudioDeviceFormat(device, &own, &frames) && own.freq > 0)
            line->period = static_cast<std::uint32_t>(std::uint64_t(std::max(frames, 0)) * format.rate / static_cast<std::uint64_t>(own.freq));
        if (!SDL_ResumeAudioStreamDevice(line->stream)) return std::unexpected(why());
        lines_.push_back(line);
        return line;
    }

private:
    std::map<std::string, SDL_AudioDeviceID> known_;
    std::vector<std::weak_ptr<Line>>         lines_;
};

}  // namespace

Had by_sdl(bool pretends) {
    SDL_SetMainReady();
    // What SDL finds wrong with itself is written, and nobody's screen has a question about it.
    SDL_SetAssertionHandler([](const SDL_AssertData* d, void*) {
        std::println(std::cerr, "openhal-audio: SDL does not hold `{}` in {}", d->condition, d->function);
        return SDL_ASSERTION_ALWAYS_IGNORE;
    }, nullptr);
    if (pretends) SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) return std::unexpected(std::format("this system has no sound: {}", why()));
    return std::make_unique<Sdl>();
}

}  // namespace openhal::audio
