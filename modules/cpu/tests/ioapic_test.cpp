// The I/O APIC as a guest programs it and as pins drive it.
import std;
import mcpplibs.mtest;
import openhal.cpu.ioapic;

using namespace mcpplibs::mtest;
using openhal::cpu::IoApic;

namespace {

// A register read and written the way the guest does: index, then window.
std::uint32_t get(IoApic& chip, std::uint32_t index) {
    chip.write(0x00, index);
    return chip.read(0x10);
}
std::vector<IoApic::Delivery> put(IoApic& chip, std::uint32_t index, std::uint32_t value) {
    chip.write(0x00, index);
    return chip.write(0x10, value);
}
// Pin `pin` sends `low` (vector, modes, mask) to `destination`.
void route(IoApic& chip, std::uint32_t pin, std::uint32_t low, std::uint32_t destination = 0) {
    put(chip, 0x11 + 2 * pin, destination << 24);
    put(chip, 0x10 + 2 * pin, low);
}

constexpr std::uint32_t kLevel = 1u << 15, kMasked = 1u << 16, kRemoteIrr = 1u << 14;

}  // namespace

UTest IoApic__ItSaysWhatItIs{"IoApic.ItSaysWhatItIs", tag{"cpu"}, clause{"HAL-CPU-PARTS"}, [] {
    IoApic chip;
    expect(eq(get(chip, 1), 0x00170011u));    // version 0x11, 24 entries
    put(chip, 0, 0xffffffff);
    expect(eq(get(chip, 0), 0x0f000000u));
    expect(eq(get(chip, 2), 0x0f000000u));
    expect(eq(chip.read(0x00), 2u));
    for (std::uint32_t pin = 0; pin < IoApic::kPins; ++pin) expect(eq(get(chip, 0x10 + 2 * pin), kMasked)) << pin;
    expect(eq(get(chip, 0x40), 0u));    // no entry there
    put(chip, 0x40, 1);
    expect(eq(chip.read(0x20), 0u));
}};

UTest IoApic__AnEdgeSendsWhatTheEntrySays{"IoApic.AnEdgeSendsWhatTheEntrySays", tag{"cpu"}, clause{"HAL-CPU-PARTS"}, [] {
    IoApic chip;
    expect(!chip.set(5, true).has_value());    // masked: the edge is lost
    route(chip, 5, 0x25, 3);
    expect(!chip.set(5, true).has_value());    // no new edge while it stays high
    chip.set(5, false);
    const auto sent = chip.set(5, true);
    expect(fatal(sent.has_value()));
    expect(eq(int{sent->vector}, 0x25));
    expect(eq(int{sent->destination}, 3));
    expect(eq(int{sent->mode}, 0));
    expect(!sent->logical);
    expect(!sent->level);
    // Lowest priority, to a logical destination; and again at once: an edge waits for nothing.
    route(chip, 23, 0x31 | 1u << 8 | 1u << 11, 0xff);
    chip.set(23, true);
    chip.set(23, false);
    const auto again = chip.set(23, true);
    expect(fatal(again.has_value()));
    expect(eq(int{again->mode}, 1));
    expect(again->logical);
    expect(!chip.set(24, true).has_value());
}};

UTest IoApic__ALevelWaitsForTheEndOfItsInterrupt{"IoApic.ALevelWaitsForTheEndOfItsInterrupt", tag{"cpu"}, clause{"HAL-CPU-PARTS"}, [] {
    IoApic chip;
    route(chip, 9, 0x40 | kLevel);
    expect(chip.set(9, true).has_value());
    expect((get(chip, 0x22) & kRemoteIrr) != 0u);
    expect(!chip.set(9, true).has_value());    // the remote IRR holds it back
    expect(chip.end_of_interrupt(0x41).empty());    // another vector's end
    expect((get(chip, 0x22) & kRemoteIrr) != 0u);
    expect(eq(chip.end_of_interrupt(0x40).size(), 1u));    // still high: again
    chip.set(9, false);
    expect(chip.end_of_interrupt(0x40).empty());
    expect((get(chip, 0x22) & kRemoteIrr) == 0u);
}};

UTest IoApic__UnmaskingSendsALevelThatIsHigh{"IoApic.UnmaskingSendsALevelThatIsHigh", tag{"cpu"}, clause{"HAL-CPU-PARTS"}, [] {
    IoApic chip;
    route(chip, 2, 0x50 | kLevel | kMasked);
    expect(!chip.set(2, true).has_value());
    const auto sent = put(chip, 0x14, 0x50 | kLevel);
    expect(eq(sent.size(), 1u));
    // An entry made edge-triggered ends what the level waited for; a kernel clears the bit this way.
    put(chip, 0x14, 0x50 | kMasked);
    expect((get(chip, 0x14) & kRemoteIrr) == 0u);
    // The delivery status and the remote IRR are not the guest's to set.
    put(chip, 0x14, 0x50 | kRemoteIrr | 1u << 12 | kMasked);
    expect(eq(get(chip, 0x14), 0x50u | kMasked));
}};
