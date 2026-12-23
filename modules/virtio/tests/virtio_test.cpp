// openhal.virtio driven as a guest's driver drives it: openhal's checks, each device's requests, queues
// that cannot be followed, and random input with a fixed seed. OPENHAL_FUZZ_ROUNDS sets how many rounds.
import std;
import mcpplibs.mtest;
import openhal.conformance;
import openhal.conformance.device;
import openhal.device;
import openhal.virtio;

using namespace mcpplibs::mtest;
using namespace openhal;

namespace {

constexpr std::size_t kMemory = 1u << 20, kGuard = 4096;
constexpr std::uint32_t kEntries = 8;

// A guest: its memory, with guards around it, and the driver's side of one device's queues.
struct Guest {
    std::vector<std::byte>     bytes = std::vector<std::byte>(kGuard + kMemory + kGuard, std::byte{0xa5});
    std::atomic<std::uint32_t> status{0};
    int                        raised{0};
    device::Device&            device;
    std::array<std::uint16_t, 8> descriptor{}, offered{}, seen{};

    explicit Guest(device::Device& d) : device(d) {
        std::ranges::fill(memory(), std::byte{0});
        device.attach(device::Memory(memory()), device::Line{&status, [this] { ++raised; }});
    }
    std::span<std::byte> memory() { return std::span(bytes).subspan(kGuard, kMemory); }
    bool guards_untouched() const {
        const auto kept = [](std::byte b) { return b == std::byte{0xa5}; };
        return std::all_of(bytes.begin(), bytes.begin() + kGuard, kept) && std::all_of(bytes.end() - kGuard, bytes.end(), kept);
    }
    void put(std::uint64_t at, std::uint64_t value, std::size_t size) {
        for (std::size_t i = 0; i < size; ++i) memory()[at + i] = static_cast<std::byte>(value >> (8 * i));
    }
    std::uint64_t get(std::uint64_t at, std::size_t size) {
        std::uint64_t value = 0;
        for (std::size_t i = size; i > 0; --i) value = value << 8 | std::to_integer<std::uint64_t>(memory()[at + i - 1]);
        return value;
    }
    void write_register(std::uint64_t offset, std::uint32_t value) {
        std::array<std::byte, 4> four;
        for (std::size_t i = 0; i < 4; ++i) four[i] = static_cast<std::byte>(value >> (8 * i));
        device.write(offset, four);
    }
    std::uint32_t read_register(std::uint64_t offset) {
        std::array<std::byte, 4> four{};
        device.read(offset, four);
        std::uint32_t value = 0;
        for (std::size_t i = 4; i > 0; --i) value = value << 8 | std::to_integer<std::uint32_t>(four[i - 1]);
        return value;
    }
    static std::uint64_t base(std::uint32_t queue) { return 0x10000 + 0x4000 * queue; }
    void start(std::uint32_t queues, std::uint32_t size = kEntries) {
        write_register(0x70, 0);
        descriptor = offered = seen = {};
        for (std::uint32_t q = 0; q < queues; ++q) {
            std::ranges::fill(memory().subspan(base(q), 0x3000), std::byte{0});
            write_register(0x30, q);
            write_register(0x38, size);
            write_register(0x80, static_cast<std::uint32_t>(base(q)));
            write_register(0x90, static_cast<std::uint32_t>(base(q) + 0x1000));
            write_register(0xa0, static_cast<std::uint32_t>(base(q) + 0x2000));
            write_register(0x44, 1);
        }
        write_register(0x70, 0xf);    // acknowledged, a driver, features taken, ready
    }
    struct Buffer { std::uint64_t at; std::uint32_t length; bool write; };
    void add(std::uint32_t queue, std::initializer_list<Buffer> buffers) {
        const auto head = descriptor[queue] % kEntries;
        std::size_t left = buffers.size();
        for (const auto& b : buffers) {
            const auto at = base(queue) + 16 * (descriptor[queue]++ % kEntries);
            put(at, b.at, 8);
            put(at + 8, b.length, 4);
            put(at + 12, (b.write ? 2u : 0u) | (--left ? 1u : 0u), 2);
            put(at + 14, descriptor[queue] % kEntries, 2);
        }
        put(base(queue) + 0x1004 + 2 * (offered[queue] % kEntries), head, 2);
        put(base(queue) + 0x1002, ++offered[queue], 2);
    }
    void kick(std::uint32_t queue) { write_register(0x50, queue); }
    // The lengths of the requests the device has finished since the last look.
    std::vector<std::uint32_t> used(std::uint32_t queue) {
        std::vector<std::uint32_t> lengths;
        const auto to = static_cast<std::uint16_t>(get(base(queue) + 0x2002, 2));
        while (seen[queue] != to) lengths.push_back(static_cast<std::uint32_t>(get(base(queue) + 0x2008 + 8 * (seen[queue]++ % kEntries), 4)));
        return lengths;
    }
    void write_text(std::uint64_t at, std::string_view text) {
        std::memcpy(memory().data() + at, text.data(), text.size());
    }
    std::string text(std::uint64_t at, std::size_t length) {
        return std::string(reinterpret_cast<const char*>(memory().data()) + at, length);
    }
};

std::span<const std::byte> bytes_of(std::string_view text) { return std::as_bytes(std::span(text)); }
auto into(std::string& out) {
    return [&out](std::span<const std::byte> b) { out.append(reinterpret_cast<const char*>(b.data()), b.size()); };
}

// A file service that answers a request with its own bytes, reversed.
struct Reversing {
    int calls{0};
    std::size_t answer(std::span<const device::Bytes> request, std::span<const device::MutableBytes> reply) {
        ++calls;
        std::vector<std::byte> all;
        for (const auto part : request) all.insert(all.end(), part.begin(), part.end());
        std::ranges::reverse(all);
        std::size_t done = 0;
        for (const auto part : reply) {
            const auto n = std::min(part.size(), all.size() - done);
            std::copy_n(all.begin() + static_cast<std::ptrdiff_t>(done), n, part.begin());
            done += n;
        }
        return done;
    }
};
static_assert(device::FileService<Reversing>);

std::string told(const conformance::Report& report) {
    std::string all;
    for (const auto& f : report.failed) all += f + "; ";
    return all;
}

}  // namespace

UTest Virtio__TheDevicesHoldOpenhalsChecks{"Virtio.TheDevicesHoldOpenhalsChecks", tag{"virtio"}, clause{"HAL-VIRTIO-DEVICES"}, [] {
    std::string out;
    Reversing service;
    virtio::Console console(into(out));
    virtio::Random random([](std::span<std::byte> b) { std::ranges::fill(b, std::byte{7}); });
    virtio::Control control("org.openlifa.openhal.control", into(out));
    virtio::Share share("work", service);
    for (device::Device* device : std::initializer_list<device::Device*>{&console, &random, &control, &share}) {
        const auto report = conformance::check_device(*device);
        expect(report.ok()) << device->describe().name << ": " << told(report);
    }
}};

UTest Virtio__TheConsoleCarriesBothWays{"Virtio.TheConsoleCarriesBothWays", tag{"virtio"}, clause{"HAL-VIRTIO-DEVICES"}, [] {
    std::string out;
    virtio::Console console(into(out));
    Guest guest(console);
    guest.start(2);
    guest.write_text(0x80000, "hello, ");
    guest.write_text(0x80100, "host\n");
    guest.add(1, {{0x80000, 7, false}, {0x80100, 5, false}});
    guest.kick(1);
    expect(eq(out, std::string("hello, host\n")));
    expect(eq(guest.used(1).size(), std::size_t{1}));
    expect(eq(guest.status.load(), 1u));
    expect(eq(guest.raised, 1));
    guest.write_register(0x64, 1);
    expect(eq(guest.read_register(0x60), 0u));

    // What is typed waits for the guest's room, and fills as much of it as there is.
    expect(eq(console.input(bytes_of("abcdef")), std::size_t{6}));
    expect(guest.used(0).empty());
    guest.add(0, {{0x90000, 4, true}});
    guest.add(0, {{0x90100, 16, true}});
    guest.kick(0);
    expect(guest.used(0) == std::vector<std::uint32_t>{4, 2});
    expect(eq(guest.text(0x90000, 4) + guest.text(0x90100, 2), std::string("abcdef")));
    // A host that types without end is told how much was taken.
    expect(eq(console.input(std::vector<std::byte>(1u << 20)), std::size_t{1u << 16}));
}};

UTest Virtio__RandomFillsWhatItIsGiven{"Virtio.RandomFillsWhatItIsGiven", tag{"virtio"}, clause{"HAL-VIRTIO-DEVICES"}, [] {
    virtio::Random random([](std::span<std::byte> b) { std::ranges::fill(b, std::byte{'r'}); });
    Guest guest(random);
    guest.start(1);
    guest.add(0, {{0x80000, 32, true}, {0x81000, 8, true}});
    guest.kick(0);
    expect(guest.used(0) == std::vector<std::uint32_t>{40});
    expect(eq(guest.text(0x80000, 32), std::string(32, 'r')));
    expect(eq(guest.text(0x80020, 1), std::string(1, '\0')));
}};

UTest Virtio__TheControlChannelIsANamedPort{"Virtio.TheControlChannelIsANamedPort", tag{"virtio"}, clause{"HAL-VIRTIO-DEVICES"}, [] {
    std::string out;
    virtio::Control control("control", into(out));
    Guest guest(control);
    guest.start(4);
    const auto say = [&](std::uint32_t id, std::uint16_t event, std::uint16_t value) {
        guest.put(0x80000, id, 4);
        guest.put(0x80004, event, 2);
        guest.put(0x80006, value, 2);
        guest.add(3, {{0x80000, 8, false}});
        guest.kick(3);
    };
    for (int i = 0; i < 3; ++i) guest.add(2, {{0x90000u + 0x100u * static_cast<unsigned>(i), 64, true}});
    say(0xffffffff, 0, 1);    // the device is ready: said of no port, as a Linux says it
    expect(eq(guest.used(2).size(), std::size_t{1}));
    expect(eq(guest.get(0x90004, 2), std::uint64_t{1}));    // a port
    say(0, 3, 1);    // the port is ready
    expect(guest.used(2) == std::vector<std::uint32_t>{15, 8});
    expect(eq(guest.text(0x90108, 7), std::string("control")));

    // Nothing is delivered to a port the guest does not hold open.
    control.input(bytes_of("early"));
    guest.add(0, {{0xa0000, 64, true}});
    guest.kick(0);
    expect(guest.used(0).empty());
    expect(!control.open());
    say(0, 6, 1);
    expect(control.open());
    expect(guest.used(0) == std::vector<std::uint32_t>{5});
    guest.write_text(0x80100, "from inside");
    guest.add(1, {{0x80100, 11, false}});
    guest.kick(1);
    expect(eq(out, std::string("from inside")));
}};

UTest Virtio__ASharedDirectoryIsAFileServicesToAnswer{"Virtio.ASharedDirectoryIsAFileServicesToAnswer", tag{"virtio"}, clause{"HAL-VIRTIO-SHARE"}, [] {
    Reversing service;
    virtio::Share share("work", service);
    Guest guest(share);
    std::array<std::byte, 4> tag{};
    share.read(0x100, tag);
    expect(eq(std::string(reinterpret_cast<const char*>(tag.data()), 4), std::string("work")));
    expect(eq(guest.read_register(0x100 + 36), 1u));
    guest.start(2);
    guest.write_text(0x80000, "abc");
    guest.write_text(0x80100, "def");
    guest.add(1, {{0x80000, 3, false}, {0x80100, 3, false}, {0x90000, 2, true}, {0x90100, 16, true}});
    guest.kick(1);
    expect(guest.used(1) == std::vector<std::uint32_t>{6});
    expect(eq(guest.text(0x90000, 2) + guest.text(0x90100, 4), std::string("fedcba")));
    expect(eq(service.calls, 1));
}};

// A service that answers when told to, as contexts of their own do.
struct Later {
    struct Asked {
        std::span<const device::Bytes>        request;
        std::span<const device::MutableBytes> reply;
        device::Done                          done;
    };
    std::vector<Asked> asked;
    device::Submit submit() {
        return [this](std::span<const device::Bytes> q, std::span<const device::MutableBytes> r, device::Done done) {
            asked.push_back({q, r, std::move(done)});
        };
    }
    // Answers one with what it asked for, from another context.
    void answer(std::size_t which) {
        std::thread([one = asked[which]] {
            std::ranges::copy(one.request[0].first(std::min(one.request[0].size(), one.reply[0].size())), one.reply[0].begin());
            one.done(one.request[0].size());
        }).join();
    }
};

UTest Virtio__ARequestIsAnsweredFromAnyContextAndInAnyOrder{"Virtio.ARequestIsAnsweredFromAnyContextAndInAnyOrder", tag{"virtio"}, clause{"HAL-VIRTIO-SHARE"}, [] {
    Later service;
    virtio::Share share("work", service.submit());
    Guest guest(share);
    guest.start(2);
    guest.write_text(0x80000, "first");
    guest.write_text(0x80100, "other");
    guest.add(1, {{0x80000, 5, false}, {0x90000, 16, true}});
    guest.add(1, {{0x80100, 5, false}, {0x90100, 16, true}});
    guest.kick(1);
    expect(fatal(eq(service.asked.size(), 2u)));
    expect(eq(share.unanswered(), 2u));
    expect(guest.used(1).empty());
    // What the guest writes over its request after it was taken is not what is answered.
    guest.write_text(0x80000, "XXXXX");
    service.answer(1);
    expect(guest.used(1) == std::vector<std::uint32_t>{5});
    expect(eq(guest.text(0x90100, 5), std::string("other")));
    expect(eq(guest.raised, 1));
    service.answer(0);
    expect(guest.used(1) == std::vector<std::uint32_t>{5});
    expect(eq(guest.text(0x90000, 5), std::string("first")));
    expect(eq(share.unanswered(), 0u));
}};

UTest Virtio__WhatIsAnsweredAfterAResetOrADetachIsDropped{"Virtio.WhatIsAnsweredAfterAResetOrADetachIsDropped", tag{"virtio"}, clause{"HAL-VIRTIO-SHARE"}, [] {
    Later service;
    auto share = std::make_unique<virtio::Share>("work", service.submit());
    Guest guest(*share);
    const auto ask = [&] {
        guest.start(2);
        guest.write_text(0x80000, "hello");
        guest.add(1, {{0x80000, 5, false}, {0x90000, 16, true}});
        guest.kick(1);
    };
    const auto untouched = [&] { return guest.text(0x90000, 5) == std::string(5, '\0'); };
    ask();
    guest.write_register(0x70, 0);    // reset
    service.answer(0);
    expect(untouched());
    expect(eq(guest.raised, 0));
    ask();
    share->detach();
    service.answer(1);
    expect(untouched());
    expect(eq(guest.raised, 0));
    // The guest takes the queue down and leaves it without a size, or with its rings anywhere.
    share->attach(device::Memory(guest.memory()), device::Line{&guest.status, [&guest] { ++guest.raised; }});
    for (const auto ring : {std::uint32_t{0}, std::uint32_t{0x10001}}) {
        ask();
        guest.write_register(0x30, 1);
        guest.write_register(0x44, 0);
        guest.write_register(0x38, 0);
        guest.write_register(0xa0, ring);
        service.answer(service.asked.size() - 1);
        expect(untouched());
        expect(eq(guest.raised, 0));
        expect(!share->broken());
    }
    ask();
    guest.write_register(0xa0, 0x10001);    // a queue in use stays where it was set up
    service.answer(service.asked.size() - 1);
    expect(guest.used(1) == std::vector<std::uint32_t>{5});

    // A device that is gone before its service has answered.
    Later other;
    auto gone = std::make_unique<virtio::Share>("work", other.submit());
    Guest second(*gone);
    second.start(2);
    second.add(1, {{0x80000, 5, false}, {0x90000, 16, true}});
    second.kick(1);
    expect(fatal(eq(other.asked.size(), 1u)));
    gone.reset();
    other.answer(0);
    expect(eq(second.raised, 0));
}};

// A service that answers where it is asked, and a guest that offers one more request whenever one is answered,
// more than the device holds at a time: the answers follow each other, and do not nest.
UTest Virtio__AnswersFromWithinTheSubmissionDoNotNest{"Virtio.AnswersFromWithinTheSubmissionDoNotNest", tag{"virtio"}, clause{"HAL-VIRTIO-SHARE"}, clause{"HAL-VIRTIO-UNTRUSTED"}, [] {
    constexpr std::uint32_t entries = 256, wanted = 1000;
    Guest* driver = nullptr;
    std::uint16_t offered = 0;
    std::uint32_t calls = 0;
    std::uintptr_t low = ~std::uintptr_t{0}, high = 0;
    const auto offer = [&] { driver->put(Guest::base(1) + 0x1002, ++offered, 2); };
    virtio::Share share("work", device::Submit([&](std::span<const device::Bytes>, std::span<const device::MutableBytes>, device::Done done) {
        const char here = 0;
        low = std::min(low, reinterpret_cast<std::uintptr_t>(&here));
        high = std::max(high, reinterpret_cast<std::uintptr_t>(&here));
        if (++calls < wanted) offer();
        done(4);
    }));
    Guest guest(share);
    driver = &guest;
    guest.start(2, entries);
    // Every place of the ring names the same request: a few bytes, and half a megabyte of room.
    guest.add(1, {{0x7f000, 4, false}, {0x80000, 0x80000, true}});
    for (std::uint32_t i = 1; i < entries; ++i) offer();
    offered = entries;
    guest.put(Guest::base(1) + 0x1002, offered, 2);
    guest.kick(1);
    expect(ge(calls, wanted));
    expect(eq(share.unanswered(), 0u));
    expect(lt(high - low, std::uintptr_t{4096}));
    expect(guest.guards_untouched());
}};

UTest Virtio__AQueueThatCannotBeFollowedStopsTheDevice{"Virtio.AQueueThatCannotBeFollowedStopsTheDevice", tag{"virtio"}, clause{"HAL-VIRTIO-UNTRUSTED"}, [] {
    std::string out;
    virtio::Console console(into(out));
    Guest guest(console);
    const auto refused = [&](std::string_view what, auto damage, std::uint32_t size = kEntries) {
        guest.start(2, size);
        guest.add(1, {{0x80000, 4, false}, {0x80100, 4, false}});
        damage();
        const auto before = out.size();
        guest.kick(1);
        expect(console.broken()) << what;
        expect(eq(out.size(), before)) << what;
        expect((guest.read_register(0x70) & 64) != 0) << what;    // the guest is told
        expect((guest.read_register(0x60) & 2) != 0) << what;
    };
    const auto first = Guest::base(1);
    refused("a buffer outside", [&] { guest.put(first, kMemory, 8); });
    refused("a buffer that runs out", [&] { guest.put(first + 8, kMemory, 4); });
    refused("a length that wraps", [&] { guest.put(first, ~0ull - 1, 8); });
    refused("an indirect descriptor", [&] { guest.put(first + 12, 4, 2); });
    refused("a chain that turns back", [&] { guest.put(first + 16 + 12, 1, 2); guest.put(first + 16 + 14, 0, 2); });
    refused("a next beyond the queue", [&] { guest.put(first + 14, kEntries, 2); });
    refused("a head beyond the queue", [&] { guest.put(first + 0x1004, 0xffff, 2); });
    refused("more offered than the queue holds", [&] { guest.put(first + 0x1002, kEntries + 1, 2); });
    refused("a size that is no power of two", [] {}, 7);
    refused("a queue larger than offered", [] {}, 512);
    refused("a ring outside", [&] { guest.write_register(0x30, 1); guest.write_register(0x44, 0); guest.write_register(0x94, 1); guest.write_register(0x44, 1); });
    refused("a table outside", [&] { guest.write_register(0x30, 1); guest.write_register(0x44, 0); guest.write_register(0x80, kMemory - 16); guest.write_register(0x44, 1); });
    expect(guest.guards_untouched());

    // A reset puts it right.
    guest.start(2);
    expect(!console.broken());
    guest.write_text(0x80000, "again");
    guest.add(1, {{0x80000, 5, false}});
    guest.kick(1);
    expect(eq(out, std::string("again")));
}};

// Queues set up as a driver does and then damaged at random, registers written at random: the devices
// finish what they can follow and touch nothing outside the guest's memory.
UTest Virtio__RandomInputNeitherFailsNorReachesOutside{"Virtio.RandomInputNeitherFailsNorReachesOutside", tag{"virtio"}, clause{"HAL-VIRTIO-UNTRUSTED"}, [] {
    const char* asked = std::getenv("OPENHAL_FUZZ_ROUNDS");
    const auto rounds = asked ? std::stoull(asked) : 100'000ull;
    std::mt19937_64 random{20261223};
    std::string out;
    Reversing service;
    virtio::Console console(into(out));
    virtio::Random noise([](std::span<std::byte> b) { std::ranges::fill(b, std::byte{3}); });
    virtio::Control control("control", into(out));
    // The shared directory is answered at once or some rounds later, in any order.
    std::vector<std::function<void()>> later;
    virtio::Share share("work", device::Submit([&](std::span<const device::Bytes> q, std::span<const device::MutableBytes> r, device::Done done) {
        if (random() % 2) done(service.answer(q, r));
        else later.push_back([&service, q, r, done = std::move(done)] { done(service.answer(q, r)); });
    }));
    const auto answer_one = [&] {
        const auto which = random() % later.size();
        auto one = std::move(later[which]);
        later.erase(later.begin() + static_cast<std::ptrdiff_t>(which));
        one();
    };
    std::array<std::pair<virtio::Mmio*, std::uint32_t>, 4> devices{{{&console, 2}, {&noise, 1}, {&control, 4}, {&share, 2}}};
    std::vector<std::unique_ptr<Guest>> guests;
    for (const auto& [device, queues] : devices) guests.push_back(std::make_unique<Guest>(*device));

    std::uint64_t finished = 0, broke = 0;
    // A number as a damaged driver would write it: mostly near what is valid.
    const auto some = [&]() -> std::uint64_t {
        switch (random() % 6) {
            case 0: return random() % 16;
            case 1: return random() % kMemory;
            case 2: return kMemory - random() % 64;
            case 3: return ~0ull - random() % 64;
            case 4: return 0x80000 + random() % 0x1000;
            default: return random();
        }
    };
    for (std::uint64_t round = 0; round < rounds; ++round) {
        const auto which = random() % devices.size();
        auto& guest = *guests[which];
        const auto [device, queues] = devices[which];
        if (device->broken() || random() % 32 == 0) {
            broke += device->broken();
            guest.start(queues);
        }
        const auto queue = static_cast<std::uint32_t>(random() % queues);
        guest.add(queue, {{0x80000 + random() % 0x1000, static_cast<std::uint32_t>(random() % 128), random() % 2 == 0},
                          {0x90000 + random() % 0x1000, static_cast<std::uint32_t>(random() % 128), random() % 2 == 0}});
        for (auto n = random() % 3; n > 0; --n) {
            const auto size = std::size_t{1} << random() % 4;
            guest.put(Guest::base(queue) + (random() % 0x3000) / (random() % 2 ? 1 : 64) % (0x3000 - 8), some(), size);
        }
        if (random() % 16 == 0) guest.write_register(random() % 0x120 & ~3u, static_cast<std::uint32_t>(some()));
        if (random() % 64 == 0) {    // the queue taken down, whatever is unanswered, and left as it may be
            guest.write_register(0x30, queue);
            guest.write_register(0x44, 0);
            guest.write_register(0x38, static_cast<std::uint32_t>(some()));
            guest.write_register(0xa0, static_cast<std::uint32_t>(some()));
            if (random() % 2) guest.write_register(0x44, 1);
        }
        if (random() % 64 == 0) {
            console.input(bytes_of("typed"));
            control.input(bytes_of("sent"));
        }
        guest.kick(queue);
        if (!later.empty() && random() % 3 == 0) answer_one();
        finished += guest.used(queue).size();
        guest.offered[queue] = static_cast<std::uint16_t>(guest.get(Guest::base(queue) + 0x1002, 2));
        if (out.size() > 1u << 20) out.clear();
    }
    share.detach();
    while (!later.empty()) answer_one();    // too late to be written anywhere
    for (const auto& guest : guests) expect(guest->guards_untouched());
    // The input reaches the devices' work, not only their refusals.
    expect(gt(finished, rounds / 20)) << finished;
    expect(gt(broke, rounds / 1000)) << broke;
}};
