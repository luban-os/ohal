// openhal.cpu.whp.pc: what a PC has and the Windows Hypervisor Platform does not give a machine: the I/O
// APIC, the 8254 with port 0x61, and a pair of 8259 that hold their masks and send nothing; and what the
// guest is told of its processor. Portable, so that it is tested on every system.
export module openhal.cpu.whp.pc;

import std;
import openhal.cpu.ioapic;
import openhal.cpu.pit;

export namespace openhal::cpu::whp {

class Pc {
public:
    // `send` carries an interrupt to the local APICs; `armed` says the timer was written, so that whoever
    // waits for its tick looks again. Both are called under this object's lock.
    Pc(std::function<void(const IoApic::Delivery&)> send, std::function<void()> armed)
        : send_(std::move(send)), armed_(std::move(armed)) {}

    // One byte at a port: true where it is the PC's, and `value` is written or becomes what is read.
    bool port(std::uint16_t port, bool write, std::uint8_t& value, std::uint64_t now);
    // True where the access is the I/O APIC's.
    bool memory(std::uint64_t address, std::uint32_t size, bool write, std::uint64_t& value);
    // A device's interrupt on line `line`: an edge on that pin.
    void line(std::uint32_t line);
    void end_of_interrupt(std::uint8_t vector);
    // Raises line 0 where channel 0's output rose since the last call, once however often it did; the time
    // it rises next, or nothing.
    std::optional<std::uint64_t> tick(std::uint64_t now);

private:
    void pulse(std::uint32_t line);

    std::mutex                                    mutex_;
    std::function<void(const IoApic::Delivery&)>  send_;
    std::function<void()>                         armed_;
    IoApic                                        ioapic_;
    Pit                                           pit_;
    std::array<std::uint8_t, 2>                   masks_ { 0xff, 0xff };    // of the two 8259
    std::array<std::uint8_t, 2>                   edges_ {};               // their edge and level registers
    std::uint64_t                                 ticked_ { 0 };
};

// CPUID's four registers.
struct Identity {
    std::uint32_t eax { 0 }, ebx { 0 }, ecx { 0 }, edx { 0 };
};
// The leaves whose answer is `identified`: the provider asks for their exits.
inline constexpr std::array<std::uint32_t, 5> kIdentifiedLeaves{0x1, 0xb, 0x1f, 0x40000000, 0x80000007};
// What processor `processor` of `processors` is told for `leaf`, of what the platform would tell it: that a
// hypervisor is there (one no kernel knows), its own number, and no x2APIC, VMX, SMX or MONITOR, which
// this machine does not hold; and, where the host's time stamp counter is invariant, that the guest's is: the
// platform leaves that out, and a Linux of several processors on AMD then keeps no time by the counter.
Identity identified(std::uint32_t leaf, Identity given, std::uint32_t processor, std::uint32_t processors, bool invariant);

}  // namespace openhal::cpu::whp

module :private;

namespace openhal::cpu::whp {

namespace {

constexpr std::array<std::uint16_t, 2> kPicCommands{0x20, 0xa0}, kPicData{0x21, 0xa1}, kPicEdges{0x4d0, 0x4d1};

std::optional<std::size_t> which(const std::array<std::uint16_t, 2>& ports, std::uint16_t port) {
    if (port == ports[0]) return 0;
    if (port == ports[1]) return 1;
    return std::nullopt;
}

}  // namespace

bool Pc::port(std::uint16_t port, bool write, std::uint8_t& value, std::uint64_t now) {
    const std::lock_guard lock(mutex_);
    if (Pit::has(port)) {
        if (!write) value = pit_.read(port, now);
        else {
            pit_.write(port, value, now);
            armed_();
        }
        return true;
    }
    if (const auto pic = which(kPicData, port)) {
        if (write) masks_[*pic] = value;
        else value = masks_[*pic];
        return true;
    }
    if (const auto pic = which(kPicEdges, port)) {
        if (write) edges_[*pic] = value;
        else value = edges_[*pic];
        return true;
    }
    if (which(kPicCommands, port)) {
        if (!write) value = 0;    // nothing pends and nothing is in service
        return true;
    }
    return false;
}

bool Pc::memory(std::uint64_t address, std::uint32_t size, bool write, std::uint64_t& value) {
    if (address < IoApic::kBase || address >= IoApic::kBase + IoApic::kSize) return false;
    const std::lock_guard lock(mutex_);
    const auto offset = static_cast<std::uint32_t>(address - IoApic::kBase);
    if (size != 4) {
        if (!write) value = 0;
    } else if (!write) value = ioapic_.read(offset);
    else
        for (const auto& delivery : ioapic_.write(offset, static_cast<std::uint32_t>(value))) send_(delivery);
    return true;
}

void Pc::pulse(std::uint32_t line) {
    if (const auto delivery = ioapic_.set(line, true)) send_(*delivery);
    ioapic_.set(line, false);
}

void Pc::line(std::uint32_t line) {
    const std::lock_guard lock(mutex_);
    pulse(line);
}

void Pc::end_of_interrupt(std::uint8_t vector) {
    const std::lock_guard lock(mutex_);
    for (const auto& delivery : ioapic_.end_of_interrupt(vector)) send_(delivery);
}

std::optional<std::uint64_t> Pc::tick(std::uint64_t now) {
    const std::lock_guard lock(mutex_);
    auto next = pit_.next_tick(ticked_);
    if (next && *next <= now) {
        pulse(0);
        next = pit_.next_tick(now);
    }
    ticked_ = now;
    return next;
}

Identity identified(std::uint32_t leaf, Identity given, std::uint32_t processor, std::uint32_t processors, bool invariant) {
    constexpr std::uint32_t kMonitor = 1u << 3, kVmx = 1u << 5, kSmx = 1u << 6, kX2apic = 1u << 21, kHypervisor = 1u << 31;
    constexpr std::uint32_t kThreads = 1u << 28;    // edx: more than one logical processor
    if (leaf == 0x1) {
        given.ebx = (given.ebx & 0xffffu) | std::min(processors, 255u) << 16 | processor << 24;
        given.ecx = (given.ecx & ~(kMonitor | kVmx | kSmx | kX2apic)) | kHypervisor;
        if (processors > 1) given.edx |= kThreads;
    } else if ((leaf == 0xb || leaf == 0x1f) && (given.eax || given.ebx)) given.edx = processor;
    else if (leaf == 0x80000007 && invariant) given.edx |= 1u << 8;
    else if (leaf == 0x40000000) given = {.eax = 0x40000000};
    return given;
}

}  // namespace openhal::cpu::whp
