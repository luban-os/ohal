// The 8254 and port 0x61 with the time given to them.
import std;
import mcpplibs.mtest;
import openhal.cpu.pit;

using namespace mcpplibs::mtest;
using openhal::cpu::Pit;

namespace {

constexpr std::uint64_t kSecond = 1'000'000'000;
// The nanoseconds of `ticks` of the timer's clock, rounded up.
constexpr std::uint64_t after(std::uint64_t ticks) { return (ticks * kSecond + Pit::kHertz - 1) / Pit::kHertz; }

// A control word, then a count, low byte first.
void program(Pit& pit, std::uint8_t channel, std::uint8_t mode, std::uint16_t count, std::uint64_t now) {
    pit.write(0x43, static_cast<std::uint8_t>(channel << 6 | 3 << 4 | mode << 1), now);
    pit.write(static_cast<std::uint16_t>(0x40 + channel), static_cast<std::uint8_t>(count), now);
    pit.write(static_cast<std::uint16_t>(0x40 + channel), static_cast<std::uint8_t>(count >> 8), now);
}
std::uint16_t latched(Pit& pit, std::uint8_t channel, std::uint64_t now) {
    pit.write(0x43, static_cast<std::uint8_t>(channel << 6), now);
    const auto low = pit.read(static_cast<std::uint16_t>(0x40 + channel), now + after(100));    // the latch holds
    const auto high = pit.read(static_cast<std::uint16_t>(0x40 + channel), now + after(200));
    return static_cast<std::uint16_t>(low | high << 8);
}
bool out2(Pit& pit, std::uint64_t now) { return pit.read(0x61, now) & 0x20; }

}  // namespace

// As Linux calibrates its TSC: the gate, mode 0, and port 0x61 read until the output goes high.
UTest Pit__ChannelTwoCountsDownBehindTheGate{"Pit.ChannelTwoCountsDownBehindTheGate", tag{"cpu"}, clause{"HAL-CPU-PARTS"}, [] {
    Pit pit;
    const std::uint64_t start = 3600 * 100 * kSecond;    // a long-running host
    pit.write(0x61, 0x01, start);
    program(pit, 2, 0, 11932, start);    // 10 ms
    expect(!out2(pit, start));
    expect(!out2(pit, start + 9'990'000));
    expect(out2(pit, start + after(11932) + 1000));
    expect(eq(pit.read(0x61, start) & 0x03, 0x01));
    // With the gate low it does not go on.
    program(pit, 2, 0, 1000, start);
    pit.write(0x61, 0x00, start + after(400));
    expect(eq(latched(pit, 2, start + after(900)), std::uint16_t{600}));
    expect(!out2(pit, start + after(5000)));
    pit.write(0x61, 0x01, start + after(5000));
    expect(!out2(pit, start + after(5598)));
    expect(out2(pit, start + after(5601)));
}};

UTest Pit__ItIsReadWhileItCountsOrWhenLatched{"Pit.ItIsReadWhileItCountsOrWhenLatched", tag{"cpu"}, clause{"HAL-CPU-PARTS"}, [] {
    Pit pit;
    pit.write(0x61, 0x01, 0);
    program(pit, 2, 0, 0xffff, 0);
    // Unlatched reads give the live count, the low byte and then the high one.
    const std::uint64_t now = after(0x1234);
    const auto low = pit.read(0x42, now);
    const auto high = pit.read(0x42, now);
    expect(eq(low | high << 8, 0xffff - 0x1234));
    expect(eq(latched(pit, 2, after(5)), std::uint16_t{0xfffa}));
    // Past zero the counter goes on from the top.
    expect(eq(latched(pit, 2, after(0x10000)), std::uint16_t{0xffff}));
    // The read-back command latches the status too: the output, the access, the mode.
    pit.write(0x43, 0xc8, after(0x20000));    // status and count of channel 2
    expect(eq(int{pit.read(0x42, after(0x20000))}, 0xb0));
    // A count written in one byte, and one in decimal.
    pit.write(0x43, 0x90, 0);    // channel 2, the low byte only, mode 0
    pit.write(0x42, 100, 0);
    expect(eq(int{pit.read(0x42, after(30))}, 70));
    pit.write(0x43, 0xb1, 0);    // channel 2, both bytes, mode 0, BCD
    pit.write(0x42, 0x00, 0);
    pit.write(0x42, 0x10, 0);    // 1000
    expect(eq(latched(pit, 2, after(1)), std::uint16_t{0x0999}));
}};

UTest Pit__ARateAndASquareWave{"Pit.ARateAndASquareWave", tag{"cpu"}, clause{"HAL-CPU-PARTS"}, [] {
    Pit pit;
    pit.write(0x61, 0x01, 0);
    program(pit, 2, 2, 100, 0);
    expect(out2(pit, after(98)));
    expect(!out2(pit, after(99)));
    expect(out2(pit, after(100)));
    expect(eq(latched(pit, 2, after(250)), std::uint16_t{50}));
    program(pit, 2, 3, 10, 0);
    for (std::uint64_t tick = 0; tick < 20; ++tick) expect(eq(out2(pit, after(tick)), tick % 10 < 5)) << tick;
    expect(eq(latched(pit, 2, after(2)), std::uint16_t{6}));    // by two
}};

UTest Pit__ChannelZeroTicks{"Pit.ChannelZeroTicks", tag{"cpu"}, clause{"HAL-CPU-PARTS"}, [] {
    Pit pit;
    expect(!pit.next_tick(0).has_value());
    program(pit, 0, 2, 11932, 0);    // 100 a second
    auto at = pit.next_tick(0);
    expect(fatal(at.has_value()));
    expect(eq(*at, after(11932)));
    at = pit.next_tick(*at);
    expect(fatal(at.has_value()));
    expect(eq(*at, after(2 * 11932)));
    program(pit, 0, 0, 1000, after(5));    // once
    at = pit.next_tick(after(5));
    expect(fatal(at.has_value()));
    expect(eq(*at, after(1005)));
    expect(!pit.next_tick(*at).has_value());
    pit.write(0x43, 0x30, after(2000));    // a control word with no count yet: nothing
    expect(!pit.next_tick(after(2000)).has_value());
}};
