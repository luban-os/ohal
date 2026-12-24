// What the Windows provider answers itself, played as a guest does it; on every system.
import std;
import mcpplibs.mtest;
import openhal.cpu.ioapic;
import openhal.cpu.whp.pc;

using namespace mcpplibs::mtest;
using openhal::cpu::IoApic;
namespace whp = openhal::cpu::whp;

namespace {

struct Board {
    std::vector<IoApic::Delivery> sent;
    int                           armed { 0 };
    whp::Pc                       pc { [this](const IoApic::Delivery& d) { sent.push_back(d); }, [this] { ++armed; } };

    void out(std::uint16_t port, std::uint8_t value, std::uint64_t now = 0) { expect(pc.port(port, true, value, now)) << port; }
    std::uint8_t in(std::uint16_t port, std::uint64_t now = 0) {
        std::uint8_t value = 0xee;
        expect(pc.port(port, false, value, now)) << port;
        return value;
    }
    // A register of the I/O APIC, by its index and window.
    void set(std::uint32_t index, std::uint64_t value) {
        std::uint64_t at = index;
        expect(pc.memory(IoApic::kBase, 4, true, at));
        expect(pc.memory(IoApic::kBase + 0x10, 4, true, value));
    }
};

}  // namespace

UTest Pc__ItsPortsAreItsAndNoOthers{"Pc.ItsPortsAreItsAndNoOthers", tag{"cpu"}, clause{"HAL-CPU-PARTS"}, [] {
    Board board;
    // The 8259 pair: masks and edge registers are held, nothing ever pends.
    expect(eq(int{board.in(0x21)}, 0xff));
    board.out(0x21, 0xfb);
    board.out(0xa1, 0xfe);
    expect(eq(int{board.in(0x21)}, 0xfb));
    expect(eq(int{board.in(0xa1)}, 0xfe));
    board.out(0x20, 0x11);
    expect(eq(int{board.in(0x20)}, 0));
    board.out(0x4d1, 0x0c);
    expect(eq(int{board.in(0x4d1)}, 0x0c));
    // The timer's ports and port 0x61.
    board.out(0x61, 0x01);
    expect(eq(board.in(0x61) & 0x03, 0x01));
    expect(board.armed > 0);
    for (const std::uint16_t port : {0x10, 0x11, 0x64, 0x80, 0x3f8, 0x505, 0x601, 0x605}) {
        std::uint8_t value = 0;
        expect(!board.pc.port(port, true, value, 0)) << port;
        expect(!board.pc.port(port, false, value, 0)) << port;
    }
}};

UTest Pc__ALineGoesThroughTheIoApic{"Pc.ALineGoesThroughTheIoApic", tag{"cpu"}, clause{"HAL-CPU-PARTS"}, [] {
    Board board;
    board.pc.line(5);
    expect(board.sent.empty());    // masked
    board.set(0x1a, 0x25);
    board.pc.line(5);
    board.pc.line(5);    // each is an edge
    expect(fatal(eq(board.sent.size(), 2u)));
    expect(eq(int{board.sent[0].vector}, 0x25));
    std::uint64_t value = 0;
    expect(!board.pc.memory(0xfee00000, 4, false, value));
    expect(!board.pc.memory(0xfec01000, 4, false, value));
}};

UTest Pc__ChannelZeroRaisesLineZero{"Pc.ChannelZeroRaisesLineZero", tag{"cpu"}, clause{"HAL-CPU-PARTS"}, [] {
    Board board;
    board.set(0x10, 0x30);
    expect(!board.pc.tick(0).has_value());
    board.out(0x43, 0x34, 1000);    // channel 0, both bytes, mode 2
    board.out(0x40, 0x9c, 1000);
    board.out(0x40, 0x2e, 1000);    // 11932: 100 a second
    const auto first = board.pc.tick(2000);
    expect(fatal(first.has_value()));
    expect(*first > 10'000'000u && *first < 10'002'000u) << *first;
    expect(board.sent.empty());
    const auto second = board.pc.tick(*first);
    expect(fatal(second.has_value()));
    expect(eq(board.sent.size(), 1u));
    // Three periods missed raise the line once.
    const auto later = board.pc.tick(*second + 25'000'000);
    expect(eq(board.sent.size(), 2u));
    expect(fatal(later.has_value()));
    expect(*later > *second + 25'000'000 && *later <= *second + 35'100'000) << *later;
}};

UTest Pc__TheGuestIsToldOfItsProcessor{"Pc.TheGuestIsToldOfItsProcessor", tag{"cpu"}, clause{"HAL-CPU-PARTS"}, [] {
    const whp::Identity given{.eax = 0x906ea, .ebx = 0x07100800, .ecx = 0x00200028 | 1u << 6, .edx = 0x0f8bfbff};
    const auto one = whp::identified(1, given, 3, 4, false);
    expect(eq(one.eax, 0x906eau));
    expect(eq(one.ebx >> 24, 3u));
    expect(eq(one.ebx >> 16 & 0xff, 4u));
    expect(eq(one.ebx & 0xffff, 0x0800u));
    expect(eq(one.ecx, 1u << 31));    // a hypervisor; no MONITOR, VMX, SMX or x2APIC
    expect((one.edx & 1u << 28) != 0u);
    const auto topology = whp::identified(0xb, {.eax = 1, .ebx = 2, .ecx = 0x100, .edx = 7}, 3, 4, false);
    expect(eq(topology.edx, 3u));
    expect(eq(whp::identified(0x1f, {}, 3, 4, false).edx, 0u));    // no such leaf stays none
    // The counter is said to be invariant where the host's is, and not otherwise.
    expect(eq(whp::identified(0x80000007, {.edx = 1}, 0, 2, true).edx, 0x101u));
    expect(eq(whp::identified(0x80000007, {.edx = 1}, 0, 2, false).edx, 1u));
    const auto hypervisor = whp::identified(0x40000000, {.eax = 0x40000005, .ebx = 0x7263694d}, 0, 1, false);
    expect(eq(hypervisor.eax, 0x40000000u));
    expect(eq(hypervisor.ebx, 0u));
}};
