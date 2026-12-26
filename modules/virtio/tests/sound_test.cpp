// openhal.virtio.sound driven as a guest's driver drives it: its streams, frames played and recorded at the
// owner's pace, what it refuses, and random input with a fixed seed.
import std;
import mcpplibs.mtest;
import openhal.conformance;
import openhal.conformance.machine;
import openhal.machine;
import openhal.virtio;
import openhal.virtio.sound;
import openhal.virtio.harness;

using namespace mcpplibs::mtest;
using namespace openhal;
using namespace openhal::virtio::harness;

namespace {

constexpr std::uint32_t kOk = 0x8000, kBad = 0x8001, kNotSupported = 0x8002;
constexpr std::uint32_t kPcmInfo = 0x100, kSet = 0x101, kPrepare = 0x102, kRelease = 0x103, kStart = 0x104, kStop = 0x105;
constexpr std::uint64_t kAsk = 0x80000, kAnswer = 0x81000, kBuffers = 0xa0000;

std::string words(std::initializer_list<std::uint32_t> values) {
    std::string out;
    for (const auto v : values)
        for (std::size_t i = 0; i < 4; ++i) out.push_back(static_cast<char>(v >> (8 * i)));
    return out;
}
std::uint32_t word(const std::string& s, std::size_t at) {
    std::uint32_t v = 0;
    for (std::size_t i = 4; i > 0; --i) v = v << 8 | static_cast<unsigned char>(s.at(at + i - 1));
    return v;
}
// Stereo, signed 16-bit, 48000 frames a second.
std::string parameters(std::uint32_t stream, std::uint32_t buffer = 4096, std::uint32_t period = 1024, std::uint32_t formed = 0x00070502) {
    return words({kSet, stream, buffer, period, 0, formed});
}

struct Card {
    std::string   said;    // what the owner was told of the streams
    virtio::Sound sound{[this](audio::Direction d, bool running) {
        said += std::format("{}{} ", d == audio::Direction::output ? "out" : "in", running ? "+" : "-");
    }};
    Guest         guest{sound};
    std::uint32_t queued{0};

    Card() { guest.start(4); }

    std::string ask(const std::string& request) {
        guest.write_text(kAsk, request);
        guest.add(0, {{kAsk, static_cast<std::uint32_t>(request.size()), false}, {kAnswer, 256, true}});
        guest.kick(0);
        const auto used = guest.used(0);
        return used.size() == 1 ? guest.text(kAnswer, used[0]) : std::string(4, '\0');
    }
    std::uint32_t status(const std::string& request) { return word(ask(request), 0); }
    // A buffer of the output: its stream, its samples, and room for its status. Says where the status lies.
    std::uint64_t play_from(const std::string& samples) {
        const auto at = kBuffers + 0x1000 * queued++;
        guest.write_text(at, words({0}) + samples);
        guest.add(2, {{at, static_cast<std::uint32_t>(4 + samples.size()), false}, {at + 0x800, 8, true}});
        guest.kick(2);
        return at + 0x800;
    }
    // A buffer of the input, with room for `size` bytes of samples. Says where they will lie.
    std::uint64_t record_into(std::uint32_t size) {
        const auto at = kBuffers + 0x1000 * queued++;
        guest.write_text(at, words({1}));
        guest.add(3, {{at, 4, false}, {at + 0x100, size + 8, true}});
        guest.kick(3);
        return at + 0x100;
    }
};

std::string bytes_from(std::span<const std::byte> b) { return std::string(reinterpret_cast<const char*>(b.data()), b.size()); }

}  // namespace

UTest Virtio__ASoundDeviceHoldsOpenhalsChecks{"Virtio.ASoundDeviceHoldsOpenhalsChecks", tag{"virtio"}, clause{"HAL-VIRTIO-SOUND"}, [] {
    virtio::Sound sound;
    const auto report = conformance::check_device(sound);
    expect(report.ok()) << told(report);
}};

UTest Virtio__ASoundDeviceSaysItsStreams{"Virtio.ASoundDeviceSaysItsStreams", tag{"virtio"}, clause{"HAL-VIRTIO-SOUND"}, [] {
    Card card;
    expect(eq(card.guest.read_register(0x008), 25u));
    std::array<std::byte, 12> config{};
    card.sound.read(0x100, config);
    expect(eq(std::to_integer<int>(config[0]), 0) && eq(std::to_integer<int>(config[4]), 2) && eq(std::to_integer<int>(config[8]), 0));

    const auto info = card.ask(words({kPcmInfo, 0, 2, 32}));
    expect(fatal(eq(info.size(), std::size_t{4 + 64}) && eq(word(info, 0), kOk)));
    for (std::size_t stream = 0; stream < 2; ++stream) {
        const std::size_t at = 4 + 32 * stream;
        expect(eq(word(info, at + 8), 1u << 5) && eq(word(info, at + 16), 1u << 7));    // S16, 48000
        expect(eq(static_cast<int>(info[at + 24]), static_cast<int>(stream)));          // out, then in
        expect(eq(static_cast<int>(info[at + 25]), 2) && eq(static_cast<int>(info[at + 26]), 2));
    }
    expect(eq(card.status(words({kPcmInfo, 1, 2, 32})), kBad));
    expect(eq(card.status(words({kPcmInfo, 0, 2, 8})), kBad));
    expect(eq(card.status(words({1, 0, 0, 24})), kOk) && eq(card.status(words({0x200, 0, 0, 24})), kOk));    // no jacks, no maps
    expect(eq(card.status(words({1, 0, 1, 24})), kBad));
    expect(eq(card.status(words({2, 0, 0, 0})), kNotSupported));    // nothing to remap

    expect(eq(card.status(parameters(2)), kBad));
    expect(eq(card.status(parameters(0, 4096, 1000)), kBad));
    expect(eq(card.status(parameters(0, 4096, 1024, 0x00070501)), kNotSupported));    // one channel
    expect(eq(card.status(parameters(0, 4096, 1024, 0x00060502)), kNotSupported));    // 44100
    expect(eq(card.status(words({kStart, 0})), kBad));                                // not prepared
    expect(card.said.empty());
}};

UTest Virtio__ASoundDevicePlaysAtTheOwnersPace{"Virtio.ASoundDevicePlaysAtTheOwnersPace",
    tag{"virtio"}, clause{"HAL-VIRTIO-SOUND"}, [] {
    Card card;
    expect(eq(card.status(parameters(0)), kOk) && eq(card.status(words({kPrepare, 0})), kOk));
    const auto first = card.play_from("aaaabbbbcccc"), second = card.play_from("ddddeeee");
    std::array<std::byte, 8> some{};
    expect(eq(card.sound.play(some), std::size_t{0}));    // not started
    expect(eq(card.status(words({kStart, 0})), kOk));
    expect(eq(card.said, std::string("out+ ")));
    expect(card.guest.used(2).empty());
    expect(eq(card.sound.play(some), std::size_t{8}) && eq(bytes_from(some), std::string("aaaabbbb")));
    expect(card.guest.used(2).empty());                   // not all of it yet
    const auto raised = card.guest.raised;
    expect(eq(card.sound.play(some), std::size_t{8}) && eq(bytes_from(some), std::string("ccccdddd")));
    expect(card.guest.used(2) == std::vector<std::uint32_t>{8} && eq(card.guest.raised, raised + 1));
    expect(eq(card.guest.get(first, 4), kOk) && eq(card.guest.get(first + 4, 4), 8u));    // what is still to go
    std::array<std::byte, 11> more{};
    expect(eq(card.sound.play(more), std::size_t{4}));    // whole frames, and no more than there are
    expect(card.guest.used(2) == std::vector<std::uint32_t>{8} && eq(card.guest.get(second + 4, 4), 0u));
    // Stopped, then released: what was queued is given back unplayed.
    const auto third = card.play_from("ffff");
    expect(eq(card.status(words({kStop, 0})), kOk));
    expect(eq(card.sound.play(some), std::size_t{0}) && card.guest.used(2).empty());
    expect(eq(card.status(words({kRelease, 0})), kOk));
    expect(card.guest.used(2) == std::vector<std::uint32_t>{8} && eq(card.guest.get(third, 4), kOk));
    expect(eq(card.said, std::string("out+ out- ")));
    // A buffer for another stream is refused.
    card.guest.write_text(kBuffers, words({1}) + "xxxx");
    card.guest.add(2, {{kBuffers, 8, false}, {kBuffers + 0x800, 8, true}});
    card.guest.kick(2);
    expect(card.guest.used(2) == std::vector<std::uint32_t>{8} && eq(card.guest.get(kBuffers + 0x800, 4), kBad));
}};

UTest Virtio__ASoundDeviceRecordsWhatItIsGiven{"Virtio.ASoundDeviceRecordsWhatItIsGiven",
    tag{"virtio"}, clause{"HAL-VIRTIO-SOUND"}, [] {
    Card card;
    expect(eq(card.status(parameters(1)), kOk) && eq(card.status(words({kPrepare, 1})), kOk) && eq(card.status(words({kStart, 1})), kOk));
    expect(eq(card.sound.record(bytes_of("1111")), std::size_t{0}));    // no room yet
    const auto at = card.record_into(8);
    expect(eq(card.sound.record(bytes_of("11112222333")), std::size_t{8}));
    expect(card.guest.used(3) == std::vector<std::uint32_t>{16});
    expect(eq(card.guest.text(at, 8), std::string("11112222")) && eq(card.guest.get(at + 8, 4), kOk));
    // A buffer filled in part is given back with what it holds.
    const auto part = card.record_into(8);
    expect(eq(card.sound.record(bytes_of("4444")), std::size_t{4}) && card.guest.used(3).empty());
    expect(eq(card.status(words({kStop, 1})), kOk) && eq(card.status(words({kRelease, 1})), kOk));
    expect(card.guest.used(3) == std::vector<std::uint32_t>{12} && eq(card.guest.text(part, 4), std::string("4444")));
    expect(eq(card.said, std::string("in+ in- ")));
    // A reset gives nothing back and stops what ran.
    expect(eq(card.status(words({kPrepare, 1})), kOk) && eq(card.status(words({kStart, 1})), kOk));
    card.record_into(8);
    card.guest.start(4);
    expect(eq(card.said, std::string("in+ in- in+ in- ")));
    expect(eq(card.sound.record(bytes_of("5555")), std::size_t{0}) && card.guest.used(3).empty());
}};

UTest Virtio__RandomInputOfASoundDeviceNeitherFailsNorReachesOutside{"Virtio.RandomInputOfASoundDeviceNeitherFailsNorReachesOutside",
    tag{"virtio"}, clause{"HAL-VIRTIO-UNTRUSTED"}, clause{"HAL-VIRTIO-SOUND"}, [] {
    const char* wanted = std::getenv("OPENHAL_FUZZ_ROUNDS");
    const auto rounds = wanted ? std::stoull(wanted) : 100'000ull;
    std::mt19937_64 random{20261229};
    virtio::Sound sound;
    Guest guest(sound);
    std::optional<Scribbler> other(std::in_place, guest.memory(), 20261230);
    std::array<std::byte, 256> samples{};
    std::uint64_t played = 0, recorded = 0, finished = 0;
    for (std::uint64_t round = 0; round < rounds; ++round) {
        if (sound.broken() || round % 4096 == 0) guest.start(4);
        const std::uint32_t stream = random() % 2;
        std::string request;
        switch (random() % 6) {
            case 0: request = parameters(stream); break;
            case 1: request = words({kPrepare, stream}); break;
            case 2: request = words({kStart, stream}); break;
            case 3: request = words({random() % 4 ? kStart : random() % 2 ? kStop : kRelease, stream}); break;
            case 4: request = words({kPcmInfo, static_cast<std::uint32_t>(random() % 3), static_cast<std::uint32_t>(random() % 3), 32}); break;
            default: request = parameters(stream, static_cast<std::uint32_t>(random() % 5000), static_cast<std::uint32_t>(random() % 2000));
        }
        if (random() % 8 == 0) request[random() % request.size()] = static_cast<char>(random());
        const std::uint32_t queue = random() % 2 ? 0u : 2 + random() % 2;
        const auto at = 0x80000 + random() % 64;
        guest.write_text(at, queue ? words({random() % 16 ? queue - 2 : static_cast<std::uint32_t>(random())}) : request);
        guest.add(queue, {{at, static_cast<std::uint32_t>(queue ? 4 + random() % 64 : request.size()), false},
                          {0x90000, static_cast<std::uint32_t>(random() % 16 ? 128 : random() % 16), true}});
        if (random() % 64 == 0) guest.put(Guest::base(queue) + (random() % 0x3000) / 8 * 8, random() % 2 ? random() % kMemory : random(), 8);
        guest.kick(queue);
        played += sound.play(std::span(samples).first(random() % samples.size()));
        recorded += sound.record(std::span(samples).first(random() % samples.size()));
        for (std::uint32_t q : {0u, 2u, 3u}) finished += guest.used(q).size();
    }
    other.reset();
    sound.detach();
    expect(guest.guards_untouched());
    expect(gt(played, 0u) && gt(recorded, 0u)) << played << recorded;
    expect(gt(finished, rounds / 10)) << finished;
}};

// A buffer is 256 KiB at most, and a stream holds as many as its queue: each at the bound and one past it.
UTest Virtio__ASoundDeviceHoldsSoMuch{"Virtio.ASoundDeviceHoldsSoMuch", tag{"virtio"}, clause{"HAL-VIRTIO-UNTRUSTED"},
    clause{"HAL-VIRTIO-SOUND"}, [] {
    constexpr std::uint32_t kLargest = 1u << 18, kQueue = 256;
    Card card;
    expect(eq(card.status(parameters(0, 2 * (kLargest + 4), kLargest + 4)), kBad)) << "a period";
    expect(eq(card.status(parameters(0, kLargest, kLargest)), kOk));
    expect(eq(card.status(words({kPrepare, 0})), kOk));
    Guest& guest = card.guest;
    for (const std::uint32_t size : {kLargest, kLargest + 4}) {
        guest.write_text(kBuffers, words({0}));
        guest.add(2, {{kBuffers, 4 + size, false}, {kBuffers + 0x50000, 8, true}});
        guest.kick(2);
        // A buffer taken is answered once it was played; one that is not, at once.
        expect(eq(guest.used(2).size(), size > kLargest ? 1u : 0u)) << size;
    }
    expect(eq(guest.get(kBuffers + 0x50000, 4), std::uint64_t{kBad}));

    // The queue full of buffers, and one more: it is taken when one of them was played, as it is then.
    Card full;
    expect(eq(full.status(parameters(0, 4, 4)), kOk));
    expect(eq(full.status(words({kPrepare, 0})), kOk));
    Guest& driver = full.guest;
    driver.start(4, kQueue);
    expect(eq(full.status(parameters(0, 4, 4)), kOk));
    expect(eq(full.status(words({kPrepare, 0})), kOk));
    const auto queued = [&](std::uint32_t which, std::string_view samples) {
        const auto at = kBuffers + 16 * which;
        driver.write_text(at, words({0}) + std::string(samples));
        const auto entry = Guest::base(2) + 16 * (2 * (which % (kQueue / 2)));
        driver.put(entry, at, 8), driver.put(entry + 8, 8, 4), driver.put(entry + 12, 1, 2), driver.put(entry + 14, entry / 16 % 256 + 1, 2);
        driver.put(entry + 16, kBuffers + 0x50000, 8), driver.put(entry + 24, 8, 4), driver.put(entry + 28, 2, 2);
        driver.put(Guest::base(2) + 0x1004 + 2 * (which % kQueue), 2 * (which % (kQueue / 2)), 2);
        driver.put(Guest::base(2) + 0x1002, which + 1, 2);
        driver.kick(2);
    };
    for (std::uint32_t i = 0; i < kQueue; ++i) queued(i, "aaaa");
    queued(kQueue, "xxxx");
    driver.write_text(kBuffers + 16 * kQueue + 4, "yyyy");    // written over before it could be taken
    expect(eq(full.status(words({kStart, 0})), kOk));
    std::vector<std::byte> samples(4 * (kQueue + 1));
    std::size_t played = 0;
    while (const auto n = full.sound.play(std::span(samples).subspan(played, 4))) {
        played += n;
        driver.kick(2);    // the driver says again that there is something to take
        if (played == samples.size()) break;
    }
    expect(fatal(eq(played, samples.size())));
    expect(eq(bytes_from(std::span(samples).last(4)), std::string("yyyy")));
}};
