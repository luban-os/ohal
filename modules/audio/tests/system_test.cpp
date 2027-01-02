// The system's own sound against openhal's check. By itself it is SDL's pretended endpoints, which are there everywhere and are heard
// by nobody. OPENHAL_TEST_SOUND says which of the system's is asked instead: `system` for what the program takes, `devices` for the
// kernel's own on Linux; that is for a system whose sound is no person's.
import std;
import mcpplibs.mtest;
import openhal.audio.native;
import openhal.audio.system;
import openhal.client.sound;
import openhal.conformance;
import openhal.conformance.audio;

using namespace mcpplibs::mtest;
using namespace openhal;
using namespace openhal::audio;
using namespace std::chrono_literals;

namespace {

std::string_view asked() {
    const auto* const said = std::getenv("OPENHAL_TEST_SOUND");
    return said ? said : "";
}

Had has() {
    if (asked() == "system") return sound();
    if (asked() == "devices") {
        if (auto devices = by_devices()) return devices;
        return std::unexpected("there is no device");
    }
    return by_sdl(true);
}

struct Harness {
    std::unique_ptr<Backend>                   backend;
    std::shared_ptr<link::End>                 end;
    std::jthread                               provides;
    std::optional<link::Inbox>                 inbox;
    std::vector<std::shared_ptr<link::Shared>> made;

    explicit Harness(std::unique_ptr<Backend> with) : backend{std::move(with)} {
        auto ends = link::End::pair();
        if (!ends) return;
        end      = std::move(ends->first);
        provides = std::jthread{[this, other = std::move(ends->second)] { audio::serve(other, *backend); }};
        inbox.emplace(end);
    }
    std::span<std::byte> memory(std::uint64_t bytes) {
        auto shared = link::Shared::make(bytes);
        return shared ? made.emplace_back(*std::move(shared))->bytes() : std::span<std::byte>{};
    }
    void send(const Message& m) { end->send(encode(m), provider::handles_of(m) ? std::span(&made.back()->file(), 1) : std::span<const link::Held>{}); }
    std::optional<Message> receive() {
        const auto received = inbox->wait(10s);
        if (!received) return std::nullopt;
        auto m = decode(received->bytes);
        return m ? std::optional(*std::move(m)) : std::nullopt;
    }
};

}  // namespace

UTest System__HoldsWhatOpenhalAsks{"System.HoldsWhatOpenhalAsks", tag{"audio"}, clause{"HAL-AUDIO-SYSTEM"}, [] {
    auto had = has();
    expect(fatal(had.has_value())) << (had ? "" : had.error());
    Harness harness{*std::move(had)};
    const auto report = conformance::check_audio(harness);
    for (const auto& line : report.failed) expect(false) << line;
    expect(report.held >= 20) << report.held;
}};

UTest System__SeveralAreHeardAtOnce{"System.SeveralAreHeardAtOnce", tag{"audio"}, clause{"HAL-AUDIO-SYSTEM"}, [] {
    auto had = has();
    expect(fatal(had.has_value())) << (had ? "" : had.error());
    auto ends = link::End::pair();
    expect(fatal(ends.has_value()));
    std::jthread provides{[&, end = std::move(ends->second)] { audio::serve(end, **had); }};
    auto met = client::Sound::at({std::move(ends->first), nullptr});
    expect(fatal(met.has_value()));
    auto& sound = *met;
    for (int i = 0; i < 100 && sound->endpoints().empty(); ++i) std::this_thread::sleep_for(20ms);
    const auto endpoints = sound->endpoints();
    for (const auto& e : endpoints)
        std::println("      {} `{}` [{}] {} Hz, {} channels{}", e.device.kind == Kind::AudioInput ? "in " : "out", e.device.name, e.device.id, e.is.rate, e.is.channels, e.is.is_default ? ", the default" : "");
    const auto out = std::ranges::find_if(endpoints, [](const auto& e) { return e.device.kind == Kind::AudioOutput; });
    expect(fatal(out != endpoints.end()));
    // The default one and the same by its number, in forms that are none's own: silence, for as long as it lasts.
    std::vector<std::shared_ptr<client::Stream>> all;
    for (const auto& [format, device] : {std::pair{Format{44100, 2, Sample::float32}, 0u}, {Format{16000, 1, Sample::integer16}, out->is.device}, {Format{96000, 6, Sample::float32}, 0u}}) {
        auto stream = sound->stream({.format = format, .frames = 16384, .device = device});
        expect(fatal(stream.has_value()));
        all.push_back(*stream);
        const std::vector<std::byte> quiet(format.rate / 10 * format.frame_bytes());
        expect((*stream)->put(quiet) == format.rate / 10);
    }
    const auto begun = std::chrono::steady_clock::now();
    for (auto& s : all) s->start();
    for (auto& s : all) expect(s->drained(5s)) << s->closed().value_or("it is late");
    const auto passed = std::chrono::steady_clock::now() - begun;
    expect(passed < 3s) << std::chrono::duration<double>(passed).count();
    for (auto& s : all) expect(!s->closed() && s->delay() < 2s);
    // What is recorded comes at the pace it is recorded at; what it is is nobody's business.
    if (std::ranges::none_of(endpoints, [](const auto& e) { return e.device.kind == Kind::AudioInput; })) return;
    auto in = sound->stream({.direction = Direction::input, .format = {16000, 1}, .frames = 8192});
    expect(fatal(in.has_value()));
    (*in)->start();
    std::vector<std::byte> taken(1600 * 2);
    for (int i = 0; i < 5; ++i) expect(fatal((*in)->wait(1600, 5s) && (*in)->take(taken) == 1600u)) << (*in)->closed().value_or("nothing came");
}};

// A small room between the two says that its user would be heard soon: what the provider holds beyond it is no more than the room, but for what
// the system itself takes.
UTest System__ASmallRoomIsHeardSoon{"System.ASmallRoomIsHeardSoon", tag{"audio"}, clause{"HAL-AUDIO-SYSTEM"}, [] {
    auto had = has();
    expect(fatal(had.has_value())) << (had ? "" : had.error());
    auto ends = link::End::pair();
    expect(fatal(ends.has_value()));
    std::jthread provides{[&, end = std::move(ends->second)] { audio::serve(end, **had); }};
    auto met = client::Sound::at({std::move(ends->first), nullptr});
    expect(fatal(met.has_value()));
    constexpr Format format{48000, 2, Sample::float32};
    const auto beyond = [&](std::uint32_t room) {
        auto stream = (*met)->stream({.format = format, .frames = room});
        expect(fatal(stream.has_value()));
        const std::vector<std::byte> quiet(room / 4 * format.frame_bytes());
        while ((*stream)->put(quiet) != 0) {}
        (*stream)->start();
        // A first quarter is taken before anything is heard, and more once the endpoint begins: one that nobody has used for a while does when it
        // likes (PulseAudio's without a device has two seconds of silence made by then).
        expect(fatal((*stream)->wait(room / 2, 10s))) << (*stream)->closed().value_or("the endpoint did not begin");
        while ((*stream)->put(quiet) != 0) {}
        std::vector<double> all;
        // It is told a few times a second; the first is none of it yet.
        for (const auto begun = std::chrono::steady_clock::now(); std::chrono::steady_clock::now() - begun < 1500ms;) {
            if (!(*stream)->wait(room / 4, 2s)) break;
            if (std::chrono::steady_clock::now() - begun > 700ms) all.push_back(std::chrono::duration<double, std::milli>((*stream)->delay()).count() - double((*stream)->under_way()) / 48);
            (*stream)->put(quiet);
        }
        expect(fatal(!all.empty())) << (*stream)->closed().value_or("nothing more was taken");
        std::ranges::sort(all);
        return all[all.size() / 2];
    };
    const auto small = beyond(1024), large = beyond(16384);
    std::println("      beyond a room of 21 ms {:.1f} ms, and beyond one of 341 ms {:.1f} ms", small, large);
    expect(small <= large + 5) << small << large;
    if (asked() == "system") expect(small <= 1024 / 48.0 + 12) << small;
}};

// openhal §5.8, before it starts and while it plays: what lies beyond the ring follows what its user says, and nothing is missing for it.
UTest System__HowSoonIsItsUsersToSay{"System.HowSoonIsItsUsersToSay", tag{"audio"}, clause{"HAL-AUDIO-SYSTEM"}, [] {
    auto had = has();
    expect(fatal(had.has_value())) << (had ? "" : had.error());
    auto ends = link::End::pair();
    expect(fatal(ends.has_value()));
    std::jthread provides{[&, end = std::move(ends->second)] { audio::serve(end, **had); }};
    auto met = client::Sound::at({std::move(ends->first), nullptr});
    expect(fatal(met.has_value()));
    constexpr Format        format{48000, 2, Sample::float32};
    constexpr std::uint32_t kRoom = 32768, kPiece = 1024;
    auto stream = (*met)->stream({.format = format, .frames = kRoom, .latency = 200ms});
    expect(fatal(stream.has_value()));
    auto& s = **stream;
    const std::vector<std::byte> quiet(kPiece * format.frame_bytes());
    while (s.put(quiet) != 0) {}
    s.start();
    expect(fatal(s.wait(kRoom / 2, 10s))) << s.closed().value_or("the endpoint did not begin");
    while (s.put(quiet) != 0) {}
    const auto lacked = s.lacked();
    const auto beyond = [&](std::chrono::nanoseconds most) {
        expect(s.latency(most));
        std::vector<double> all;
        for (const auto begun = std::chrono::steady_clock::now(); std::chrono::steady_clock::now() - begun < 2s;) {
            if (!s.wait(kPiece, 2s)) break;
            if (std::chrono::steady_clock::now() - begun > 1200ms) all.push_back(std::chrono::duration<double, std::milli>(s.delay()).count() - double(s.under_way()) / 48);
            s.put(quiet);
        }
        expect(fatal(!all.empty())) << s.closed().value_or("nothing more was taken");
        std::ranges::sort(all);
        return all[all.size() / 2];
    };
    const auto much = beyond(200ms), little = beyond(0ns), much_again = beyond(200ms);
    std::println("      beyond the ring {:.1f} ms where 200 ms may lie there, {:.1f} ms where as little as can be, and then {:.1f} ms", much, little, much_again);
    expect(little <= much + 5 && little <= much_again + 5 && much <= 200 + 60 && much_again <= 200 + 60) << much << little << much_again;
    // A device of SDL's stays as its first stream asked for it, and names its endpoints so.
    const auto endpoints = (*met)->endpoints();
    const bool by_sdl    = std::ranges::any_of(endpoints, [](const auto& e) { return e.device.id.starts_with("out:"); });
    if (asked() == "system" && !by_sdl) expect(little <= 15 && much >= 100 && much_again >= 100) << much << little << much_again;
    expect(s.lacked() == lacked) << s.lacked() - lacked;
}};
