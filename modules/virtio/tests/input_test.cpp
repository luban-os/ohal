// openhal.virtio.input driven as a guest's driver drives it: what it says of itself through the
// configuration space, reports given whole or not at all, and random input with a fixed seed.
import std;
import mcpplibs.mtest;
import openhal.conformance;
import openhal.conformance.machine;
import openhal.machine;
import openhal.virtio;
import openhal.virtio.input;
import openhal.virtio.harness;

using namespace mcpplibs::mtest;
using namespace openhal;
using namespace openhal::virtio::harness;

namespace {

using Shape = virtio::Input::Kind;

// What the selection gives: the union, as far as its size says.
std::string asked(Guest& guest, std::uint8_t select, std::uint8_t which = 0) {
    const std::array<std::byte, 1> s{std::byte{select}}, w{std::byte{which}};
    guest.device.write(0x100, s);
    guest.device.write(0x101, w);
    std::array<std::byte, 136> config{};
    guest.device.read(0x100, config);
    const auto size = std::to_integer<std::size_t>(config[2]);
    return std::string(reinterpret_cast<const char*>(config.data()) + 8, std::min<std::size_t>(size, 128));
}
bool has(const std::string& bits, unsigned code) { return code / 8 < bits.size() && (bits[code / 8] >> (code % 8) & 1); }
std::uint32_t at32(const std::string& s, std::size_t i) {
    std::uint32_t v = 0;
    for (std::size_t k = 4; k > 0; --k) v = v << 8 | static_cast<unsigned char>(s[i + k - 1]);
    return v;
}

// An event as it lies in the guest's memory: type, code, value.
std::array<std::uint64_t, 3> event(Guest& guest, std::uint64_t at) { return {guest.get(at, 2), guest.get(at + 2, 2), guest.get(at + 4, 4)}; }

}  // namespace

UTest Virtio__AnInputDeviceHoldsOpenhalsChecks{"Virtio.AnInputDeviceHoldsOpenhalsChecks", tag{"virtio"}, clause{"HAL-VIRTIO-INPUT"}, [] {
    for (const auto kind : {Shape::keyboard, Shape::pointer, Shape::touch}) {
        virtio::Input input(kind);
        const auto report = conformance::check_device(input);
        expect(report.ok()) << told(report);
    }
}};

UTest Virtio__AnInputDeviceSaysWhatItIs{"Virtio.AnInputDeviceSaysWhatItIs", tag{"virtio"}, clause{"HAL-VIRTIO-INPUT"}, [] {
    virtio::Input keyboard(Shape::keyboard), pointer(Shape::pointer), touch(Shape::touch);
    Guest keys(keyboard), points(pointer), touches(touch);
    expect(eq(keys.read_register(0x008), 18u));
    expect(eq(asked(keys, 0x01), std::string("openhal keyboard")));
    expect(eq(asked(keys, 0x03).size(), std::size_t{8}));
    const auto letters = asked(keys, 0x11, 1);    // EV_KEY
    expect(has(letters, 1) && has(letters, 30) && has(letters, 248) && !has(letters, 0) && !has(letters, 0x110));
    expect(!asked(keys, 0x11, 0x14).empty());     // it repeats
    expect(asked(keys, 0x11, 3).empty() && asked(keys, 0x12, 0).empty() && asked(keys, 0x10).empty());

    const auto buttons = asked(points, 0x11, 1);
    expect(has(buttons, 0x110) && has(buttons, 0x111) && has(buttons, 0x112) && !has(buttons, 0x14a));
    expect(has(asked(points, 0x11, 2), 8) && has(asked(points, 0x11, 3), 0) && has(asked(points, 0x11, 3), 1));
    for (const std::uint8_t axis : {std::uint8_t{0}, std::uint8_t{1}}) {
        const auto range = asked(points, 0x12, axis);
        expect(fatal(range.size() == 20));
        expect(eq(at32(range, 0), 0u) && eq(at32(range, 4), 32767u));
    }
    expect(asked(points, 0x10).empty());

    expect(has(asked(touches, 0x10), 1));    // the screen is what is touched
    expect(has(asked(touches, 0x11, 1), 0x14a) && has(asked(touches, 0x11, 3), 0x2f) && has(asked(touches, 0x11, 3), 0x39));
    expect(eq(at32(asked(touches, 0x12, 0x2f), 4), 9u));
    expect(asked(touches, 0x7f).empty() && asked(touches, 0x01, 1).empty());
}};

UTest Virtio__AnInputDeviceGivesAReportWholeOrNotAtAll{"Virtio.AnInputDeviceGivesAReportWholeOrNotAtAll",
    tag{"virtio"}, clause{"HAL-VIRTIO-INPUT"}, [] {
    int room = 0;
    virtio::Input input(Shape::pointer, [&room] { ++room; });
    Guest guest(input);
    guest.start(2);
    const std::array<machine::InputEvent, 3> report{{{3, 0, 100}, {3, 1, 200}, {1, 0x110, 1}}};
    for (std::uint64_t i = 0; i < 2; ++i) guest.add(0, {{0x80000 + 16 * i, 8, true}});
    guest.kick(0);
    expect(!input.give(report));    // two buffers for four events
    expect(guest.used(0).empty() && eq(room, 0));
    guest.add(0, {{0x80000 + 32, 8, true}});
    guest.kick(0);
    expect(eq(room, 0));    // three are not four
    guest.add(0, {{0x80000 + 48, 8, true}});
    guest.kick(0);
    expect(eq(room, 1));
    expect(input.give(report));
    expect(guest.used(0) == std::vector<std::uint32_t>(4, 8));
    expect(event(guest, 0x80000) == std::array<std::uint64_t, 3>{3, 0, 100});
    expect(event(guest, 0x80010) == std::array<std::uint64_t, 3>{3, 1, 200});
    expect(event(guest, 0x80020) == std::array<std::uint64_t, 3>{1, 0x110, 1});
    expect(event(guest, 0x80030) == std::array<std::uint64_t, 3>{0, 0, 0});    // the report's end
    expect(input.give(std::vector<machine::InputEvent>(kEntries)));    // too long for this guest's queue
    expect(guest.used(0).empty() && eq(room, 1));
    // What the guest says of its lights is taken and given back.
    guest.add(1, {{0x81000, 8, false}});
    guest.kick(1);
    expect(guest.used(1) == std::vector<std::uint32_t>{0});
}};

UTest Virtio__RandomInputOfAnInputDeviceNeitherFailsNorReachesOutside{"Virtio.RandomInputOfAnInputDeviceNeitherFailsNorReachesOutside",
    tag{"virtio"}, clause{"HAL-VIRTIO-UNTRUSTED"}, clause{"HAL-VIRTIO-INPUT"}, [] {
    const char* wanted = std::getenv("OPENHAL_FUZZ_ROUNDS");
    const auto rounds = wanted ? std::stoull(wanted) : 100'000ull;
    std::mt19937_64 random{20261227};
    virtio::Input input(Shape::touch);
    Guest guest(input);
    std::optional<Scribbler> other(std::in_place, guest.memory(), 20261230);
    const std::vector<machine::InputEvent> report(6, machine::InputEvent{3, 0x35, 7});
    std::uint64_t given = 0, finished = 0;
    for (std::uint64_t round = 0; round < rounds; ++round) {
        if (input.broken() || round % 64 == 0) guest.start(2);
        const auto queue = static_cast<std::uint32_t>(random() % 2);
        guest.add(queue, {{0x80000 + random() % 64, static_cast<std::uint32_t>(random() % 16), queue == 0 || random() % 16 == 0}});
        if (random() % 16 == 0) guest.put(Guest::base(queue) + (random() % 0x3000) / 8 * 8, random() % 2 ? random() % kMemory : random(), 8);
        guest.kick(queue);
        const std::array<std::byte, 2> selection{static_cast<std::byte>(random()), static_cast<std::byte>(random())};
        guest.device.write(0x100 + random() % 4, std::span(selection).first(1 + random() % 2));
        std::array<std::byte, 24> config;
        guest.device.read(0x100 + random() % 200, config);
        given += input.give(std::span(report).first(random() % 6));
        finished += guest.used(queue).size();
    }
    other.reset();
    input.detach();
    expect(guest.guards_untouched());
    expect(gt(given, rounds / 20)) << given;
    expect(gt(finished, rounds / 20)) << finished;
}};
