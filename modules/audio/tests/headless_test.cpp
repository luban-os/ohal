// Sound that nobody hears against openhal's check, and what a program does with it.
import std;
import mcpplibs.mtest;
import openhal.audio.headless;
import openhal.client.sound;
import openhal.conformance;
import openhal.conformance.audio;

using namespace mcpplibs::mtest;
using namespace openhal;
using namespace openhal::audio;
using namespace std::chrono_literals;

namespace {

std::shared_ptr<link::End> provided(Backend& backend, std::jthread& on, std::vector<std::string> parts = {}) {
    auto ends = link::End::pair();
    if (!ends) return nullptr;
    on = std::jthread{[&backend, end = std::move(ends->second), parts = std::move(parts)] { audio::serve(end, backend, parts); }};
    return std::move(ends->first);
}

// openhal's harness, without a client between.
struct Harness {
    Headless                                   backend;
    std::jthread                               provides;
    std::shared_ptr<link::End>                 end;
    link::Inbox                                inbox;
    std::vector<std::shared_ptr<link::Shared>> made;

    explicit Harness(Headless::Options options, std::vector<std::string> parts = {})
        : backend{std::move(options)}, end{provided(backend, provides, std::move(parts))}, inbox{end} {}
    std::span<std::byte> memory(std::uint64_t bytes) {
        auto shared = link::Shared::make(bytes);
        return shared ? made.emplace_back(*std::move(shared))->bytes() : std::span<std::byte>{};
    }
    void send(const Message& m) { end->send(encode(m), provider::handles_of(m) ? std::span(&made.back()->file(), 1) : std::span<const link::Held>{}); }
    std::optional<Message> receive() {
        const auto received = inbox.wait(10s);
        if (!received) return std::nullopt;
        auto m = decode(received->bytes);
        return m ? std::optional(*std::move(m)) : std::nullopt;
    }
};
static_assert(conformance::AudioHarness<Harness>);

struct Room {
    Headless                       backend;
    std::jthread                   provides;
    std::shared_ptr<client::Sound> sound;
    explicit Room(Headless::Options options = {}, std::vector<std::string> parts = {}) : backend{std::move(options)} {
        if (auto met = client::Sound::at({provided(backend, provides, std::move(parts)), nullptr})) sound = *std::move(met);
    }
};

void holds(const conformance::Report& report, int least) {
    for (const auto& line : report.failed) expect(false) << line;
    expect(report.held >= least) << report.held;
}

std::vector<std::byte> counted(std::uint32_t frames, std::uint32_t from = 0) {
    std::vector<std::int16_t> out;
    for (std::uint32_t i = 0; i < frames; ++i) out.insert(out.end(), {static_cast<std::int16_t>((from + i) % 30000 + 1), static_cast<std::int16_t>(-1)});
    const auto b = std::as_bytes(std::span(out));
    return {b.begin(), b.end()};
}
// The left channel, without the silence.
std::vector<std::int16_t> left(std::span<const std::byte> sound) {
    std::vector<std::int16_t> out;
    for (std::size_t i = 0; i + 4 <= sound.size(); i += 4) {
        std::int16_t v;
        std::memcpy(&v, &sound[i], 2);
        if (v != 0) out.push_back(v);
    }
    return out;
}

}  // namespace

UTest Audio__MemoryHoldsWhatEveryProviderDoes{"Audio.MemoryHoldsWhatEveryProviderDoes", tag{"audio"}, clause{"HAL-AUDIO"}, [] {
    Harness harness{Headless::Options{}};
    holds(conformance::check_provider<Message>(harness, kInterface), 5);
}};

UTest Audio__MemoryHoldsWhatOpenhalAsks{"Audio.MemoryHoldsWhatOpenhalAsks", tag{"audio"}, clause{"HAL-AUDIO"}, [] {
    Harness both{Headless::Options{}};
    holds(conformance::check_audio(both), 20);
    Harness plays{Headless::Options{}, {"play"}};
    holds(conformance::check_audio(plays), 20);
    Harness records{Headless::Options{}, {"record"}};
    holds(conformance::check_audio(records), 4);
}};

UTest Audio__WhatIsPutIsPlayedInOrder{"Audio.WhatIsPutIsPlayedInOrder", tag{"audio"}, clause{"HAL-AUDIO"}, [] {
    Room room;
    expect(fatal(room.sound != nullptr));
    auto stream = room.sound->stream({.frames = 1024});
    expect(fatal(stream.has_value()));
    auto& s = **stream;
    s.start();
    // More than the ring holds, so that it goes round, in pieces that fit no period.
    constexpr std::uint32_t kAll = 9000;
    std::uint32_t           put  = 0;
    while (put < kAll) {
        const auto piece = std::min(kAll - put, 700u);
        expect(fatal(s.wait(piece, 5s)));
        put += s.put(counted(piece, put));
    }
    expect(s.drained(5s) && s.put({}) == 0u);
    // It has been taken out of the ring; that it was played follows.
    auto [sound, format] = room.backend.played();
    for (int i = 0; i < 500 && left(sound).size() < kAll; ++i) std::this_thread::sleep_for(10ms), std::tie(sound, format) = room.backend.played();
    const auto heard = left(sound);
    expect(format == Format{} && heard.size() == kAll) << heard.size();
    expect(std::ranges::equal(heard, left(counted(static_cast<std::uint32_t>(heard.size())))));
    expect(s.delay() < 1s && !s.closed());
}};

UTest Audio__AStreamIsAsLoudAsItsProgramSays{"Audio.AStreamIsAsLoudAsItsProgramSays", tag{"audio"}, clause{"HAL-AUDIO"}, [] {
    Room room;
    expect(fatal(room.sound != nullptr));
    for (const auto muted : {false, true}) {
        auto stream = room.sound->stream({});
        expect(fatal(stream.has_value()));
        const std::vector<std::int16_t> loud(2000, 20000);
        (*stream)->put(std::as_bytes(std::span(loud)));
        (*stream)->volume(0.5f, muted);
        (*stream)->start();
        expect((*stream)->drained(5s));
        const auto heard = left(room.backend.played().first);
        expect(heard.size() == (muted ? 0u : 1000u)) << heard.size();
        expect(std::ranges::all_of(heard, [](auto v) { return v == 10000; }));
    }
}};

// openhal §5.8: where much may lie the computer wakes seldom, where little may often, and the change of it while it plays leaves nothing out.
UTest Audio__WhereMuchMayLieItWakesSeldom{"Audio.WhereMuchMayLieItWakesSeldom", tag{"audio"}, clause{"HAL-AUDIO"}, [] {
    Room room{{.keeps = 480000}};
    expect(fatal(room.sound != nullptr));
    constexpr std::uint32_t kRoom = 65536, kPart = 48000;
    auto stream = room.sound->stream({.frames = kRoom, .latency = 400ms});
    expect(fatal(stream.has_value()));
    auto& s = **stream;
    std::uint32_t put = s.put(counted(kRoom));
    s.start();
    // For a second of sound: how often it woke.
    const auto second = [&] {
        const auto woke = room.backend.woke();
        for (std::uint32_t left = kPart; left != 0;) {
            const auto piece = std::min(left, 2000u);
            expect(fatal(s.wait(piece, 5s)));
            const auto n = s.put(counted(piece, put));
            put += n, left -= n;
        }
        return room.backend.woke() - woke;
    };
    const auto seldom = second();
    s.latency(0ns);
    (void)second();    // what lay there by then is played first
    const auto often = second();
    s.latency(400ms);
    (void)second();
    const auto seldom_again = second();
    std::println("      for a second of sound it wakes {} times where 400 ms may lie, {} times where as little as can be, and then {}", seldom, often, seldom_again);
    expect(seldom <= 5u && seldom_again <= 5u && often >= 200u) << seldom << often << seldom_again;
    expect(s.drained(5s) && s.lacked() == 0u);
    auto heard = left(room.backend.played().first);
    for (int i = 0; i < 300 && heard.size() < put; ++i) std::this_thread::sleep_for(10ms), heard = left(room.backend.played().first);
    expect(std::ranges::equal(heard, left(counted(put)))) << heard.size() << put;
}};

UTest Audio__WhatIsRecordedIsTaken{"Audio.WhatIsRecordedIsTaken", tag{"audio"}, clause{"HAL-AUDIO"}, [] {
    std::uint32_t given = 0;
    Room room{{.records_what = [&](std::span<std::byte> into, const Format& f) {
        const auto frames = static_cast<std::uint32_t>(into.size() / f.frame_bytes());
        std::ranges::copy(counted(frames, given), into.begin());
        given += frames;
    }}};
    expect(fatal(room.sound != nullptr));
    auto stream = room.sound->stream({.direction = Direction::input, .frames = 16384});    // a third of a second: a computer that stands still for a moment drops nothing
    expect(fatal(stream.has_value()));
    (*stream)->start();
    std::vector<std::byte> sound(4000 * 4);
    for (std::size_t at = 0; at < sound.size();) {
        expect(fatal((*stream)->wait(500, 5s)));
        at += (*stream)->take(std::span(sound).subspan(at, std::min<std::size_t>(sound.size() - at, 2000))) * 4;
    }
    const auto heard = left(sound);
    expect(heard.size() == 4000u);
    expect(std::ranges::equal(heard, left(counted(static_cast<std::uint32_t>(heard.size())))));
    // Nobody takes what comes: it is dropped, and counted.
    for (int i = 0; i < 100 && (*stream)->lacked() == 0; ++i) std::this_thread::sleep_for(20ms);
    expect((*stream)->lacked() > 0u);
}};

UTest Audio__EndpointsComeAndGo{"Audio.EndpointsComeAndGo", tag{"audio"}, clause{"HAL-AUDIO"}, [] {
    Room room{{.records = false}};
    expect(fatal(room.sound != nullptr));
    const auto many = [&](std::size_t n) {
        for (int i = 0; i < 100 && room.sound->endpoints().size() != n; ++i) std::this_thread::sleep_for(50ms);
        return room.sound->endpoints().size() == n;
    };
    expect(many(1) && room.sound->endpoints().at(0).is.is_default && room.sound->endpoints().at(0).device.kind == Kind::AudioOutput);
    room.backend.has_an_output(false);
    expect(many(0));
    auto stream = room.sound->stream({});
    expect(fatal(stream.has_value()));
    (*stream)->start();
    for (int i = 0; i < 100 && !(*stream)->closed(); ++i) std::this_thread::sleep_for(20ms);
    expect((*stream)->closed() == "there is no output");
    room.backend.has_an_output(true);
    expect(many(1));
    // Recording was not given.
    auto none = room.sound->stream({.direction = Direction::input});
    expect(fatal(none.has_value()));
    expect(!(*none)->wait(1, 5s) && (*none)->closed() == "recording was not given");
}};
