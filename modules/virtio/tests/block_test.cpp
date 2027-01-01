// openhal.virtio.block driven as a guest's driver drives it: its configuration, each request, what its disk
// is never asked, answers from another context, and random input with a fixed seed.
import std;
import mcpplibs.mtest;
import openhal.conformance;
import openhal.conformance.machine;
import openhal.disk;
import openhal.machine;
import openhal.virtio;
import openhal.virtio.block;
import openhal.virtio.harness;

using namespace mcpplibs::mtest;
using namespace openhal;
using namespace openhal::virtio::harness;

namespace {

constexpr std::uint32_t kIn = 0, kOut = 1, kFlush = 4, kGetId = 8, kDiscard = 11, kWriteZeroes = 13;
constexpr std::uint64_t kHeader = 0x80000, kData = 0x81000, kStatus = 0x8f000, kSegment = 0x8f100;

// A disk in memory that counts what it is asked.
struct Held {
    std::vector<std::byte> bytes;
    int calls{0}, flushes{0};
    std::vector<std::pair<std::uint64_t, std::uint64_t>> discarded;
    explicit Held(std::size_t size) : bytes(size) {
        for (std::size_t i = 0; i < size; ++i) bytes[i] = static_cast<std::byte>(i / 512 + 1);
    }
    std::uint64_t size() const { return bytes.size(); }
    bool read(std::uint64_t at, machine::MutableBytes into) {
        ++calls;
        std::ranges::copy_n(bytes.begin() + static_cast<std::ptrdiff_t>(at), static_cast<std::ptrdiff_t>(into.size()), into.begin());
        return true;
    }
    bool write(std::uint64_t at, machine::Bytes from) {
        ++calls;
        std::ranges::copy(from, bytes.begin() + static_cast<std::ptrdiff_t>(at));
        return true;
    }
    bool flush() { ++calls; ++flushes; return true; }
    bool discard(std::uint64_t at, std::uint64_t length) { ++calls; discarded.emplace_back(at, length); return true; }
    disk::Traits traits() const { return {.apart = 4096}; }
};
static_assert(disk::Disk<Held>);

void header(Guest& guest, std::uint32_t type, std::uint64_t sector) {
    guest.put(kHeader, type, 4);
    guest.put(kHeader + 4, 0, 4);
    guest.put(kHeader + 8, sector, 8);
    guest.put(kStatus, 0xff, 1);
}

// One request with its data where `write` says who fills it; the status it ends with.
std::uint64_t request(Guest& guest, std::uint32_t type, std::uint64_t sector, std::uint32_t length, bool write) {
    header(guest, type, sector);
    if (length) guest.add(0, {{kHeader, 16, false}, {kData, length, write}, {kStatus, 1, true}});
    else guest.add(0, {{kHeader, 16, false}, {kStatus, 1, true}});
    guest.kick(0);
    return guest.get(kStatus, 1);
}

// A discard or a write of zeroes: one segment of sectors.
std::uint64_t let_go(Guest& guest, std::uint32_t type, std::uint64_t sector, std::uint32_t count, std::uint32_t flags = 0) {
    header(guest, type, 0);
    guest.put(kSegment, sector, 8);
    guest.put(kSegment + 8, count, 4);
    guest.put(kSegment + 12, flags, 4);
    guest.add(0, {{kHeader, 16, false}, {kSegment, 16, false}, {kStatus, 1, true}});
    guest.kick(0);
    return guest.get(kStatus, 1);
}

std::uint64_t config(Guest& guest, std::uint64_t at, std::size_t size) {
    std::array<std::byte, 8> bytes{};
    guest.device.read(0x100 + at, std::span(bytes).first(size));
    std::uint64_t value = 0;
    for (std::size_t i = size; i > 0; --i) value = value << 8 | std::to_integer<std::uint64_t>(bytes[i - 1]);
    return value;
}

std::uint32_t features(Guest& guest) {
    guest.write_register(0x14, 0);
    return guest.read_register(0x10);
}

}  // namespace

UTest Virtio__ABlockDeviceHoldsOpenhalsChecks{"Virtio.ABlockDeviceHoldsOpenhalsChecks", tag{"virtio"}, clause{"HAL-VIRTIO-BLOCK"}, [] {
    Held disk(64 * 512);
    virtio::Block block(disk, false);
    const auto report = conformance::check_device(block);
    expect(report.ok()) << told(report);
}};

UTest Virtio__ABlockDeviceReadsAndWritesItsDisk{"Virtio.ABlockDeviceReadsAndWritesItsDisk", tag{"virtio"}, clause{"HAL-VIRTIO-BLOCK"}, [] {
    Held disk(4096 * 512 + 100);    // a half sector at the end is not the guest's
    virtio::Block block(disk, false, "disk-one");
    Guest guest(block);
    expect(eq(guest.read_register(0x008), 2u));
    expect(eq(config(guest, 0, 8), std::uint64_t{4096}));
    expect(eq(config(guest, 20, 4), std::uint64_t{512}));
    expect(eq(config(guest, 24, 1), std::uint64_t{3}));    // eight sectors are one block of its medium
    expect(eq(config(guest, 16, 2) * config(guest, 18, 1) * config(guest, 19, 1), std::uint64_t{4 * 16 * 63}));
    for (const std::uint32_t bit : {2u, 4u, 6u, 9u, 10u, 13u, 14u}) expect((features(guest) >> bit & 1) != 0) << bit;
    expect((features(guest) >> 5 & 1) == 0);    // not read-only
    guest.start(1);

    expect(eq(request(guest, kIn, 3, 1024, true), std::uint64_t{0}));
    expect(eq(guest.get(kData, 1), std::uint64_t{4}));
    expect(eq(guest.get(kData + 512, 1), std::uint64_t{5}));
    expect(guest.used(0) == std::vector<std::uint32_t>{1025});

    guest.write_text(kData, std::string(512, 'w'));
    expect(eq(request(guest, kOut, 4095, 512, false), std::uint64_t{0}));
    expect(disk.bytes[4095 * 512] == std::byte{'w'});
    expect(eq(request(guest, kFlush, 0, 0, false), std::uint64_t{0}));
    expect(eq(disk.flushes, 1));

    // The identity, and a header, a sector and the status cut up as the guest likes.
    expect(eq(request(guest, kGetId, 0, 20, true), std::uint64_t{0}));
    expect(eq(guest.text(kData, 9), std::string("disk-one\0", 9)));
    header(guest, kIn, 1);
    guest.add(0, {{kHeader, 7, false}, {kHeader + 7, 9, false}, {kData, 200, true}, {kData + 200, 312, true}, {kStatus, 1, true}});
    guest.kick(0);
    expect(eq(guest.get(kStatus, 1), std::uint64_t{0}));
    expect(eq(guest.get(kData + 511, 1), std::uint64_t{2}));

    expect(eq(let_go(guest, kDiscard, 8, 16), std::uint64_t{0}));
    expect(disk.discarded == std::vector<std::pair<std::uint64_t, std::uint64_t>>{{8 * 512, 16 * 512}});
    expect(eq(let_go(guest, kWriteZeroes, 2, 3, 1), std::uint64_t{0}));
    expect(std::ranges::all_of(std::span(disk.bytes).subspan(2 * 512, 3 * 512), [](std::byte b) { return b == std::byte{0}; }));
    expect(disk.bytes[5 * 512] == std::byte{6});
}};

UTest Virtio__ABlockDeviceAsksItsDiskOnlyWhatItHas{"Virtio.ABlockDeviceAsksItsDiskOnlyWhatItHas", tag{"virtio"}, clause{"HAL-VIRTIO-BLOCK"}, [] {
    Held disk(64 * 512);
    virtio::Block block(disk, false);
    Guest guest(block);
    guest.start(1);
    expect(eq(request(guest, kIn, 63, 1024, true), std::uint64_t{1}));    // past the end
    expect(eq(request(guest, kIn, ~0ull, 512, true), std::uint64_t{1}));
    expect(eq(request(guest, kOut, 64, 512, false), std::uint64_t{1}));
    expect(eq(request(guest, kIn, 0, 100, true), std::uint64_t{1}));    // not whole sectors
    expect(eq(request(guest, 99, 0, 0, false), std::uint64_t{2}));    // no such request
    expect(eq(let_go(guest, kDiscard, 60, 5), std::uint64_t{1}));
    expect(eq(let_go(guest, kDiscard, 0, 1, 1), std::uint64_t{2}));    // a discard asks nothing more
    expect(eq(let_go(guest, kWriteZeroes, 0, 1, 2), std::uint64_t{2}));
    expect(eq(disk.calls, 0));

    Held sealed(64 * 512);
    virtio::Block read_only(sealed, true);
    Guest second(read_only);
    expect((features(second) >> 5 & 1) != 0);
    expect((features(second) >> 13 & 3) == 0u);    // neither discard nor write zeroes
    second.start(1);
    expect(eq(request(second, kOut, 0, 512, false), std::uint64_t{1}));
    expect(eq(let_go(second, kDiscard, 0, 1), std::uint64_t{1}));
    expect(eq(let_go(second, kWriteZeroes, 0, 1), std::uint64_t{1}));
    expect(eq(sealed.calls, 0));
    expect(eq(request(second, kIn, 0, 512, true), std::uint64_t{0}));
    expect(guest.guards_untouched() && second.guards_untouched());
}};

UTest Virtio__ABlockRequestIsAnsweredFromAnyContext{"Virtio.ABlockRequestIsAnsweredFromAnyContext", tag{"virtio"}, clause{"HAL-VIRTIO-BLOCK"}, [] {
    struct Asked { machine::Transfer transfer; machine::Moved moved; };
    std::vector<Asked> asked;
    auto block = std::make_unique<virtio::Block>(64 * 512, false, machine::Move([&](const machine::Transfer& t, machine::Moved m) {
        asked.push_back({t, std::move(m)});
    }));
    Guest guest(*block);
    const auto answer = [&](std::size_t which, bool done) {
        std::thread([&, which, done] {
            std::ranges::fill(asked[which].transfer.data, std::byte{'a'});
            asked[which].moved(done);
        }).join();
    };
    const auto read = [&] {
        header(guest, kIn, 0);
        guest.put(kData, 0, 8);
        guest.add(0, {{kHeader, 16, false}, {kData, 512, true}, {kStatus, 1, true}});
        guest.kick(0);
    };
    guest.start(1);
    read();
    expect(fatal(eq(asked.size(), 1u)));
    expect(eq(block->unanswered(), 1u));
    expect(eq(guest.get(kStatus, 1), std::uint64_t{0xff}));    // not yet
    answer(0, true);
    expect(eq(guest.get(kStatus, 1), std::uint64_t{0}));
    expect(eq(guest.text(kData, 4), std::string("aaaa")));
    read();
    answer(1, false);    // the disk could not
    expect(eq(guest.get(kStatus, 1), std::uint64_t{1}));
    expect(eq(guest.get(kData, 4), std::uint64_t{0}));
    expect(eq(block->unanswered(), 0u));
    read();
    guest.write_register(0x70, 0);    // a reset: what comes later is dropped
    const int raised = guest.raised;
    answer(2, true);
    expect(eq(guest.get(kStatus, 1), std::uint64_t{0xff}));
    expect(eq(guest.raised, raised));
    guest.start(1);
    read();
    block.reset();    // a device that is gone before its disk answers
    answer(3, true);
    expect(eq(guest.get(kStatus, 1), std::uint64_t{0xff}));
}};

UTest Virtio__RandomInputOfABlockDeviceNeitherFailsNorReachesOutside{"Virtio.RandomInputOfABlockDeviceNeitherFailsNorReachesOutside",
    tag{"virtio"}, clause{"HAL-VIRTIO-UNTRUSTED"}, clause{"HAL-VIRTIO-BLOCK"}, [] {
    const char* asked = std::getenv("OPENHAL_FUZZ_ROUNDS");
    const auto rounds = asked ? std::stoull(asked) : 100'000ull;
    std::mt19937_64 random{20261224};
    Held disk(256 * 512);
    std::uint64_t beyond = 0;
    std::vector<std::function<void()>> later;
    virtio::Block block(disk.size(), false, machine::Move([&](const machine::Transfer& t, machine::Moved moved) {
        beyond += t.offset > disk.size() || t.length > disk.size() - t.offset;
        const bool ok = random() % 8 != 0;
        if (random() % 2) moved(ok);
        else later.push_back([moved = std::move(moved), ok] { moved(ok); });
    }));
    const auto answer_one = [&] {
        const auto which = random() % later.size();
        auto one = std::move(later[which]);
        later.erase(later.begin() + static_cast<std::ptrdiff_t>(which));
        one();
    };
    Guest guest(block);
    std::optional<Scribbler> other(std::in_place, guest.memory(), 20261225);
    constexpr std::array<std::uint32_t, 7> kTypes{kIn, kOut, kFlush, kGetId, kDiscard, kWriteZeroes, 3};
    std::uint64_t finished = 0;
    for (std::uint64_t round = 0; round < rounds; ++round) {
        if (block.broken() || round % 64 == 0) guest.start(1);
        header(guest, kTypes[random() % kTypes.size()], random() % 4 ? random() % 260 : random());
        guest.put(kSegment, random() % 4 ? random() % 260 : random(), 8);
        guest.put(kSegment + 8, random() % 4 ? random() % 260 : random(), 4);
        guest.put(kSegment + 12, random() % 4 ? 0 : random(), 4);
        const std::uint32_t data = static_cast<std::uint32_t>(random() % 3 ? 512 * (random() % 4) : random() % 2048);
        guest.add(0, {{kHeader, static_cast<std::uint32_t>(random() % 8 ? 16 : random() % 32), false},
                      {random() % 2 ? kData : kSegment, random() % 2 ? data : 16, random() % 2 == 0},
                      {kStatus, static_cast<std::uint32_t>(random() % 8 ? 1 : 0), random() % 8 != 0}});
        if (random() % 16 == 0) guest.put(Guest::base(0) + (random() % 0x3000) / 8 * 8, random() % 2 ? random() % kMemory : random(), 8);
        guest.kick(0);
        if (!later.empty() && random() % 2) answer_one();
        finished += guest.used(0).size();
    }
    other.reset();
    block.detach();
    while (!later.empty()) answer_one();
    expect(guest.guards_untouched());
    expect(eq(beyond, std::uint64_t{0}));    // the disk is never asked past its end
    expect(gt(finished, rounds / 20)) << finished;
}};

// The bounds of a request, each at the bound and one past it.
UTest Virtio__ABlockRequestMovesSixteenMebibytesAtMost{"Virtio.ABlockRequestMovesSixteenMebibytesAtMost",
    tag{"virtio"}, clause{"HAL-VIRTIO-UNTRUSTED"}, clause{"HAL-VIRTIO-BLOCK"}, [] {
    constexpr std::uint32_t kMost = 16u << 20, kSectors = kMost / 512;
    Held disk(std::size_t{kMost} + 4096);
    virtio::Block block(disk, false);
    Guest guest(block, std::size_t{kMost} + (2u << 20));
    guest.start(1);
    for (const auto type : {kIn, kOut}) {
        const int before = disk.calls;
        expect(eq(request(guest, type, 0, kMost, type == kIn), std::uint64_t{0})) << type;
        expect(eq(disk.calls, before + 1));
        expect(eq(request(guest, type, 0, kMost + 512, type == kIn), std::uint64_t{1})) << type;
        expect(eq(disk.calls, before + 1)) << "the disk is not asked";
    }
    // Zeroes are written from memory of the device's own, so they have the same bound; letting go moves
    // nothing, and its bound is the one the device says.
    std::vector<std::pair<machine::Transfer::Kind, std::uint64_t>> asked;
    virtio::Block large(std::uint64_t{4} << 30, false, machine::Move([&](const machine::Transfer& t, machine::Moved moved) {
        asked.emplace_back(t.kind, t.length);
        moved(true);
    }));
    Guest second(large);
    second.start(1);
    for (const auto [type, most] : {std::pair{kWriteZeroes, kSectors}, std::pair{kDiscard, 1u << 22}}) {
        expect(eq(std::uint64_t{most}, config(second, type == kDiscard ? 36 : 48, 4))) << "what the device says";
        const auto before = asked.size();
        expect(eq(let_go(second, type, 0, most), std::uint64_t{0})) << type;
        expect(fatal(eq(asked.size(), before + 1)));
        expect(eq(asked.back().second, std::uint64_t{most} * 512));
        expect(eq(let_go(second, type, 0, most + 1), std::uint64_t{1})) << type;
        expect(eq(asked.size(), before + 1));
    }
}};

// A chain's lengths come to a gibibyte at most: what is given back of it is counted in four bytes, and what a
// device does for one request has an end.
UTest Virtio__AChainOfAGibibyteIsFollowedAndALongerOneIsNot{"Virtio.AChainOfAGibibyteIsFollowedAndALongerOneIsNot",
    tag{"virtio"}, clause{"HAL-VIRTIO-UNTRUSTED"}, [] {
    constexpr std::uint32_t kEntriesOfQueue = 256, kEach = 8u << 20;
    constexpr std::uint64_t kRegion = 4u << 20;
    for (const std::uint32_t past : {0u, 1u}) {
        Held disk(64 * 512);
        virtio::Block block(disk, false);
        Guest guest(block, std::size_t{16} << 20);
        guest.start(1, kEntriesOfQueue);
        header(guest, kIn, 0);
        // The header, then one region named again and again: 127 times whole and once short of the gibibyte.
        constexpr std::uint32_t kDescriptors = 129;
        const std::uint32_t last = (1u << 30) - 16 - 127 * kEach + past;
        for (std::uint32_t i = 0; i < kDescriptors; ++i) {
            const auto at = Guest::base(0) + 16 * i;
            guest.put(at, i ? kRegion : kHeader, 8);
            guest.put(at + 8, i == 0 ? 16 : i + 1 < kDescriptors ? kEach : last, 4);
            guest.put(at + 12, (i ? 2u : 0u) | (i + 1 < kDescriptors ? 1u : 0u), 2);
            guest.put(at + 14, i + 1, 2);
        }
        guest.put(kRegion + last - 1, 0xff, 1);    // where the status of the request lies
        guest.put(Guest::base(0) + 0x1004, 0, 2);
        guest.put(Guest::base(0) + 0x1002, 1, 2);
        guest.kick(0);
        expect(eq(block.broken(), past != 0)) << past;
        // Followed, the request is more than a read may move, and is answered so.
        expect(eq(guest.get(kRegion + last - 1, 1), std::uint64_t{past ? 0xffu : 1u})) << past;
        expect(eq(disk.calls, 0));
    }
}};
