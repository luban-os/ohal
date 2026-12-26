// openhal.virtio.gpu driven as a guest's driver drives it: what it says of its screen, pictures filled from
// the guest's memory and shown, the pointer, what it refuses, and random input with a fixed seed.
import std;
import mcpplibs.mtest;
import openhal.conformance;
import openhal.conformance.machine;
import openhal.machine;
import openhal.virtio;
import openhal.virtio.gpu;
import openhal.virtio.harness;

using namespace mcpplibs::mtest;
using namespace openhal;
using namespace openhal::virtio::harness;

namespace {

constexpr std::uint32_t kDone = 0x1100, kDisplay = 0x1101, kEdid = 0x1104, kUnspecified = 0x1200, kNoMemory = 0x1201,
                        kNoScanout = 0x1202, kNoPicture = 0x1203, kWrong = 0x1205;
constexpr std::uint64_t kAsk = 0x80000, kAnswer = 0x90000, kMemoryOfPictures = 0xa0000;

void put(std::string& out, std::uint64_t value, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) out.push_back(static_cast<char>(value >> (8 * i)));
}
// A command: its header and its words of four bytes.
std::string command(std::uint32_t type, std::initializer_list<std::uint32_t> words) {
    std::string out;
    put(out, type, 4);
    out.resize(24);
    for (const auto w : words) put(out, w, 4);
    return out;
}
std::uint32_t word(const std::string& s, std::size_t at) {
    std::uint32_t v = 0;
    for (std::size_t i = 4; i > 0; --i) v = v << 8 | static_cast<unsigned char>(s.at(at + i - 1));
    return v;
}

// What the screen was given, the last time.
struct Screen {
    int          shown{0};
    std::uint32_t width{0}, height{0};
    machine::Area changed;
    std::string  pixels;    // row after row
    std::string  pointer;
    machine::Cursor at;
    virtio::Gpu  gpu{8, 4,
                     [this](const machine::Picture& p, const machine::Area& area) {
                         ++shown;
                         width = p.width, height = p.height, changed = area;
                         pixels.clear();
                         for (std::uint32_t y = 0; y < p.height; ++y)
                             pixels.append(reinterpret_cast<const char*>(p.pixels.data()) + std::size_t{y} * p.stride, std::size_t{p.width} * 4);
                     },
                     [this](const machine::Cursor& c) {
                         at = c;
                         pointer.assign(reinterpret_cast<const char*>(c.picture.pixels.data()), c.picture.pixels.size());
                     }};
    Guest guest{gpu};

    Screen() { guest.start(2); }

    // Sends a command and gives the response.
    std::string ask(const std::string& bytes, std::uint32_t queue = 0) {
        guest.write_text(kAsk, bytes);
        guest.add(queue, {{kAsk, static_cast<std::uint32_t>(bytes.size()), false}, {kAnswer, 2048, true}});
        guest.kick(queue);
        const auto used = guest.used(queue);
        return used.size() == 1 ? guest.text(kAnswer, used[0]) : std::string(24, '\0');
    }
    std::uint32_t done(std::uint32_t type, std::initializer_list<std::uint32_t> words, std::uint32_t queue = 0) {
        return word(ask(command(type, words), queue), 0);
    }
};

// A picture of 8 by 4, red first, backed by two runs of memory that lie apart: the first 7 pixels, then the rest.
void make(Screen& s, std::uint32_t id, std::uint32_t format = 67) {
    expect(eq(s.done(0x101, {id, format, 8, 4}), kDone));
    for (std::uint64_t i = 0; i < 32; ++i) {
        const auto at = i < 7 ? kMemoryOfPictures + 4 * i : kMemoryOfPictures + 0x1000 + 4 * (i - 7);
        s.guest.put(at, 0x40u << 24 | 0x30u << 16 | 0x20u << 8 | i, 4);    // bytes: i, 0x20, 0x30, 0x40
    }
    auto attach = command(0x106, {id, 2});
    put(attach, kMemoryOfPictures, 8), put(attach, 28, 4), put(attach, 0, 4);
    put(attach, kMemoryOfPictures + 0x1000, 8), put(attach, 100, 4), put(attach, 0, 4);
    expect(eq(word(s.ask(attach), 0), kDone));
}
// A pixel of what the screen was given: blue, green, red, alpha.
std::array<int, 4> pixel(const std::string& pixels, std::size_t i) {
    std::array<int, 4> out{};
    for (std::size_t c = 0; c < 4; ++c) out[c] = static_cast<unsigned char>(pixels.at(4 * i + c));
    return out;
}

}  // namespace

UTest Virtio__ADisplayHoldsOpenhalsChecks{"Virtio.ADisplayHoldsOpenhalsChecks", tag{"virtio"}, clause{"HAL-VIRTIO-GPU"}, [] {
    virtio::Gpu gpu(640, 480, {});
    const auto report = conformance::check_device(gpu);
    expect(report.ok()) << told(report);
}};

UTest Virtio__ADisplaySaysItsSizeAndTellsOfAChange{"Virtio.ADisplaySaysItsSizeAndTellsOfAChange",
    tag{"virtio"}, clause{"HAL-VIRTIO-GPU"}, [] {
    Screen s;
    expect(eq(s.guest.read_register(0x008), 16u));
    s.guest.write_register(0x14, 0);
    expect(eq(s.guest.read_register(0x10), 2u));    // EDID, and nothing in three dimensions
    std::array<std::byte, 16> config{};
    s.gpu.read(0x100, config);
    expect(eq(std::to_integer<int>(config[0]), 0) && eq(std::to_integer<int>(config[8]), 1) && eq(std::to_integer<int>(config[12]), 0));

    auto info = s.ask(command(0x100, {}));
    expect(fatal(eq(info.size(), std::size_t{24 + 16 * 24})));
    expect(eq(word(info, 0), kDisplay) && eq(word(info, 32), 8u) && eq(word(info, 36), 4u) && eq(word(info, 40), 1u));
    expect(eq(word(info, 24 + 24 + 16), 0u));    // one screen only

    const auto edid = s.ask(command(0x10a, {0, 0}));
    expect(fatal(eq(word(edid, 0), kEdid) && eq(edid.size(), std::size_t{24 + 8 + 1024}) && eq(word(edid, 24), 128u)));
    const auto block = edid.substr(32, 128);
    expect(block.substr(0, 8) == std::string("\x00\xff\xff\xff\xff\xff\xff\x00", 8));
    expect(eq(std::accumulate(block.begin(), block.end(), 0u, [](unsigned sum, char c) { return sum + static_cast<unsigned char>(c); }) % 256, 0u));
    const auto byte = [&block](std::size_t i) { return static_cast<unsigned char>(block[i]); };
    expect(eq(byte(56) | (byte(58) >> 4) << 8, 8) && eq(byte(59) | (byte(61) >> 4) << 8, 4));    // the first timing's size
    expect(eq(s.done(0x10a, {1, 0}), kNoScanout));

    const auto raised = s.guest.raised;
    expect(!s.gpu.resize(0, 100) && !s.gpu.resize(100, 4096));
    expect(s.gpu.resize(1920, 1080));
    expect(eq(s.guest.raised, raised + 1) && eq(s.guest.status.load() & 2u, 2u));
    s.gpu.read(0x100, config);
    expect(eq(std::to_integer<int>(config[0]), 1));
    const std::array<std::byte, 4> clear{std::byte{1}};
    s.gpu.write(0x104, clear);
    s.gpu.read(0x100, config);
    expect(eq(std::to_integer<int>(config[0]), 0));
    info = s.ask(command(0x100, {}));
    expect(eq(word(info, 32), 1920u) && eq(word(info, 36), 1080u));
}};

UTest Virtio__ADisplayShowsWhatTheGuestPainted{"Virtio.ADisplayShowsWhatTheGuestPainted", tag{"virtio"}, clause{"HAL-VIRTIO-GPU"}, [] {
    Screen s;
    make(s, 1);
    // All of it: from the guest's memory, onto the screen, shown.
    expect(eq(s.done(0x105, {0, 0, 8, 4, 0, 0, 1, 0}), kDone));
    expect(eq(s.done(0x103, {0, 0, 8, 4, 0, 1}), kDone));
    expect(eq(s.shown, 0));    // nothing until it is flushed
    expect(eq(s.done(0x104, {0, 0, 8, 4, 1, 0}), kDone));
    expect(fatal(eq(s.shown, 1) && eq(s.width, 8u) && eq(s.height, 4u) && eq(s.pixels.size(), std::size_t{128})));
    for (const std::size_t i : {std::size_t{0}, std::size_t{6}, std::size_t{7}, std::size_t{31}})    // red first in memory, blue first here
        expect(pixel(s.pixels, i) == std::array{0x30, 0x20, static_cast<int>(i), 0x40}) << i;
    // A part: two pixels of the second row, painted again.
    s.guest.put(kMemoryOfPictures + 0x1000 + 4 * (9 - 7), 0xffffffff, 4);
    expect(eq(s.done(0x105, {1, 1, 2, 1, 36, 0, 1, 0}), kDone));    // its place in the picture's memory
    expect(eq(s.done(0x104, {1, 1, 2, 1, 1, 0}), kDone));
    expect(eq(s.shown, 2) && eq(s.changed.x, 1u) && eq(s.changed.y, 1u) && eq(s.changed.width, 2u) && eq(s.changed.height, 1u));
    expect(pixel(s.pixels, 9) == std::array{255, 255, 255, 255});
    // The screen shows a part of the picture; what changes outside it shows nothing.
    expect(eq(s.done(0x103, {4, 2, 4, 2, 0, 1}), kDone));
    expect(eq(s.done(0x104, {0, 0, 4, 2, 1, 0}), kDone));
    expect(eq(s.shown, 2));
    expect(eq(s.done(0x104, {0, 0, 8, 4, 1, 0}), kDone));
    expect(eq(s.shown, 3) && eq(s.width, 4u) && eq(s.height, 2u) && eq(s.changed.width, 4u));
    expect(pixel(s.pixels, 0)[2] == 20 && pixel(s.pixels, 4)[2] == 28);
    // A format with no alpha is opaque.
    make(s, 2, 2);
    expect(eq(s.done(0x105, {0, 0, 8, 4, 0, 0, 2, 0}), kDone));
    expect(eq(s.done(0x103, {0, 0, 8, 4, 0, 2}), kDone) && eq(s.done(0x104, {0, 0, 8, 4, 2, 0}), kDone));
    expect(pixel(s.pixels, 3) == std::array{3, 0x20, 0x30, 255});
    // The picture on the screen is taken away: the screen shows nothing.
    expect(eq(s.done(0x102, {2, 0}), kDone));
    expect(eq(s.shown, 5) && eq(s.width, 0u));
    // A fenced command's answer says the fence.
    auto fenced = command(0x100, {});
    fenced[4] = 1, fenced[8] = 0x55;
    const auto info = s.ask(fenced);
    expect(eq(word(info, 4), 1u) && eq(word(info, 8), 0x55u));
    // A reset leaves nothing.
    expect(eq(s.done(0x103, {0, 0, 8, 4, 0, 1}), kDone));
    s.guest.start(2);
    expect(eq(s.shown, 6) && eq(s.width, 0u));
    expect(eq(s.done(0x104, {0, 0, 8, 4, 1, 0}), kNoPicture));
}};

UTest Virtio__ADisplayGivesThePointerApart{"Virtio.ADisplayGivesThePointerApart", tag{"virtio"}, clause{"HAL-VIRTIO-GPU"}, [] {
    Screen s;
    make(s, 3, 1);
    expect(eq(s.done(0x105, {0, 0, 8, 4, 0, 0, 3, 0}), kDone));
    expect(eq(s.done(0x300, {0, 5, 2, 0, 3, 1, 2, 0}, 1), kDone));    // the picture, at 5, 2, its spot at 1, 2
    expect(eq(s.at.x, 5) && eq(s.at.y, 2) && eq(s.at.hot_x, 1u) && eq(s.at.hot_y, 2u) && eq(s.pointer.size(), std::size_t{128}));
    expect(pixel(s.pointer, 1) == std::array{1, 0x20, 0x30, 0x40});
    expect(eq(s.done(0x301, {0, 0xffffffff, 3, 0, 0, 0, 0, 0}, 1), kDone));    // moved, past the left edge
    expect(eq(s.at.x, -1) && eq(s.at.y, 3) && eq(s.at.hot_x, 1u) && eq(s.pointer.size(), std::size_t{128}));
    expect(eq(s.done(0x300, {0, 0, 0, 0, 0, 0, 0, 0}, 1), kDone));
    expect(s.pointer.empty());
    expect(eq(s.done(0x300, {0, 0, 0, 0, 9, 0, 0, 0}, 1), kNoPicture));
    expect(eq(s.done(0x300, {1, 0, 0, 0, 3, 0, 0, 0}, 1), kNoScanout));
    expect(eq(s.done(0x100, {}, 1), kWrong));
}};

UTest Virtio__ADisplayRefusesWhatReachesOutside{"Virtio.ADisplayRefusesWhatReachesOutside", tag{"virtio"}, clause{"HAL-VIRTIO-GPU"}, [] {
    Screen s;
    make(s, 1);
    expect(eq(s.done(0x101, {1, 67, 8, 4}), kNoPicture));    // the number is taken
    expect(eq(s.done(0x101, {0, 67, 8, 4}), kNoPicture));
    expect(eq(s.done(0x101, {2, 5, 8, 4}), kWrong));         // no such format
    expect(eq(s.done(0x101, {2, 67, 0, 4}), kWrong));
    expect(eq(s.done(0x101, {2, 67, 16385, 1}), kWrong));
    expect(eq(s.done(0x101, {2, 67, 16384, 16384}), kNoMemory));    // a gigabyte
    expect(eq(s.done(0x105, {1, 0, 8, 4, 0, 0, 1, 0}), kWrong));    // past the right edge
    expect(eq(s.done(0x105, {0, 0, 8, 4, 0xffffffff, 0xffffffff, 1, 0}), kWrong));
    expect(eq(s.done(0x105, {0, 0, 8, 4, 4, 0, 1, 0}), kWrong));    // past the memory attached
    expect(eq(s.done(0x105, {0, 0, 8, 4, 0, 0, 7, 0}), kNoPicture));
    expect(eq(s.done(0x103, {0, 0, 8, 5, 0, 1}), kWrong));
    expect(eq(s.done(0x103, {0, 0, 8, 4, 1, 1}), kNoScanout));
    expect(eq(s.done(0x103, {0, 0, 8, 4, 0, 7}), kNoPicture));
    expect(eq(s.done(0x106, {1, 0}), kUnspecified));    // backed already
    expect(eq(s.done(0x107, {1, 0}), kDone));
    expect(eq(s.done(0x105, {0, 0, 8, 4, 0, 0, 1, 0}), kWrong));    // nothing backs it
    expect(eq(s.done(0x106, {1, 1000}), kWrong));                   // more runs than the command holds
    auto outside = command(0x106, {1, 1});
    put(outside, std::uint64_t{1} << 40, 8), put(outside, 128, 4), put(outside, 0, 4);
    expect(eq(word(s.ask(outside), 0), kDone));
    expect(eq(s.done(0x105, {0, 0, 8, 4, 0, 0, 1, 0}), kWrong));    // not the guest's memory
    expect(eq(s.done(0x999, {}), kWrong));
    expect(eq(s.shown, 0));
}};

UTest Virtio__RandomInputOfADisplayNeitherFailsNorReachesOutside{"Virtio.RandomInputOfADisplayNeitherFailsNorReachesOutside",
    tag{"virtio"}, clause{"HAL-VIRTIO-UNTRUSTED"}, clause{"HAL-VIRTIO-GPU"}, [] {
    const char* wanted = std::getenv("OPENHAL_FUZZ_ROUNDS");
    const auto rounds = wanted ? std::stoull(wanted) : 100'000ull;
    std::mt19937_64 random{20261228};
    std::uint64_t shown = 0, sum = 0, finished = 0;
    virtio::Gpu gpu(32, 32,
                    [&](const machine::Picture& p, const machine::Area& a) {
                        shown += p.width > 0;
                        if (!p.pixels.empty()) sum += std::to_integer<int>(p.pixels.back()) + a.width;
                    },
                    [&](const machine::Cursor& c) {
                        if (!c.picture.pixels.empty()) sum += std::to_integer<int>(c.picture.pixels.back());
                    });
    Guest guest(gpu);
    std::optional<Scribbler> other(std::in_place, guest.memory(), 20261230);
    constexpr std::array<std::uint32_t, 12> kTypes{0x100, 0x101, 0x102, 0x103, 0x104, 0x105, 0x106, 0x107, 0x10a, 0x300, 0x301, 0x55};
    const auto small = [&random] { return static_cast<std::uint32_t>(random() % 4 ? random() % 9 : random()); };
    for (std::uint64_t round = 0; round < rounds; ++round) {
        if (gpu.broken() || round % 4096 == 0) guest.start(2);
        const auto type = kTypes[random() % kTypes.size()];
        const std::uint32_t id = 1 + random() % 3, side = random() % 4 ? 8 : 1 + random() % 8;
        // A corner and a side of a rectangle: mostly of one that lies in the picture.
        const auto corner = [&] { return random() % 4 ? 0u : small(); };
        const auto extent = [&] { return random() % 4 ? 8u : small(); };
        std::string bytes;
        // Mostly what a driver would send, with numbers near the edges; a byte of it sometimes anything.
        if (type == 0x101) bytes = command(type, {id, 67, side, side});
        else if (type == 0x106) {
            bytes = command(type, {id, 1});
            put(bytes, random() % 2 ? kMemoryOfPictures : random() % (2 * kMemory), 8);
            put(bytes, random() % 512, 4), put(bytes, 0, 4);
        } else if (type == 0x105) bytes = command(type, {corner(), corner(), extent(), extent(), small(), 0, id, 0});
        else if (type == 0x103) bytes = command(type, {corner(), corner(), extent(), extent(), 0, static_cast<std::uint32_t>(random() % 4)});
        else if (type == 0x104) bytes = command(type, {corner(), corner(), extent(), extent(), id, 0});
        else if (type == 0x300 || type == 0x301) bytes = command(type, {0, small(), small(), 0, id, small(), small(), 0});
        else bytes = command(type, {id, 0});
        if (random() % 8 == 0) bytes[random() % bytes.size()] = static_cast<char>(random());
        if (random() % 16 == 0) bytes.resize(random() % bytes.size());
        const std::uint32_t queue = type == 0x300 || type == 0x301 ? 1 : 0;
        guest.write_text(kAsk, bytes);
        guest.add(queue, {{kAsk, static_cast<std::uint32_t>(bytes.size()), false},
                          {kAnswer, static_cast<std::uint32_t>(random() % 16 ? 2048 : random() % 32), true}});
        if (random() % 64 == 0) guest.put(Guest::base(queue) + (random() % 0x3000) / 8 * 8, random() % 2 ? random() % kMemory : random(), 8);
        guest.kick(queue);
        if (random() % 1024 == 0) gpu.resize(static_cast<std::uint32_t>(random() % 5000), static_cast<std::uint32_t>(random() % 5000));
        finished += guest.used(queue).size();
    }
    other.reset();
    gpu.detach();
    expect(guest.guards_untouched());
    expect(gt(shown, rounds / 1000)) << shown << sum;
    expect(gt(finished, rounds / 2)) << finished;
}};

// The bounds of what a display holds, each at the bound and one past it.
UTest Virtio__ADisplayHoldsSoManyPicturesRunsAndBytes{"Virtio.ADisplayHoldsSoManyPicturesRunsAndBytes",
    tag{"virtio"}, clause{"HAL-VIRTIO-UNTRUSTED"}, clause{"HAL-VIRTIO-GPU"}, [] {
    constexpr std::uint32_t kMostRuns = 16384;
    {
        Screen s;
        // A command backing picture `id` by `count` runs, too long for the usual place.
        const auto back = [&](std::uint32_t id, std::uint32_t count) {
            auto attach = command(0x106, {id, count});
            attach.resize(32 + 16 * std::size_t{count});
            s.guest.write_text(kMemoryOfPictures, attach);
            s.guest.add(0, {{kMemoryOfPictures, static_cast<std::uint32_t>(attach.size()), false}, {kAnswer, 2048, true}});
            s.guest.kick(0);
            expect(fatal(eq(s.guest.used(0).size(), 1u)));
            return word(s.guest.text(kAnswer, 24), 0);
        };
        for (std::uint32_t id = 1; id <= 17; ++id) expect(eq(s.done(0x101, {id, 67, 1, 1}), kDone));
        expect(eq(back(1, kMostRuns + 1), kWrong)) << "the runs of one picture";
        for (std::uint32_t id = 1; id <= 16; ++id) expect(eq(back(id, kMostRuns), kDone)) << id;    // 2^18 in all
        expect(eq(back(17, 1), kNoMemory)) << "the runs of all of them";
        expect(eq(s.done(0x102, {1, 0}), kDone));    // what a picture held is free with it
        expect(eq(back(17, kMostRuns), kDone));
    }
    {
        Screen s;
        std::uint32_t refused = 0;
        for (std::uint32_t id = 1; id <= 1024; ++id) refused += s.done(0x101, {id, 67, 1, 1}) != kDone;
        expect(eq(refused, 0u));
        expect(eq(s.done(0x101, {1025, 67, 1, 1}), kNoMemory)) << "1024 pictures";
    }
    Screen s;
    expect(eq(s.done(0x101, {1, 67, 16384, 4095}), kDone));    // 256 MiB but for one row of 64 KiB
    expect(eq(s.done(0x101, {2, 67, 16384, 1}), kDone));
    expect(eq(s.done(0x101, {3, 67, 1, 1}), kNoMemory)) << "256 MiB";
}};
