// openhal.cpu.ioapic: the I/O APIC (Intel 82093AA), for a hypervisor that has local APICs only. A function
// of what the guest writes and of its pins: what it sends to a local APIC is returned, not done.
export module openhal.cpu.ioapic;

import std;

export namespace openhal::cpu {

class IoApic {
public:
    static constexpr std::uint64_t kBase = 0xfec00000, kSize = 0x1000;
    static constexpr std::uint32_t kPins = 24;

    // An interrupt on its way to the local APICs, as a redirection entry says it.
    struct Delivery {
        std::uint8_t vector { 0 };
        std::uint8_t destination { 0 };
        std::uint8_t mode { 0 };          // 0 fixed, 1 lowest priority, 2 SMI, 4 NMI, 5 INIT, 7 ExtINT
        bool         logical { false };
        bool         level { false };
    };

    // A 32-bit access at `offset` into the window: the index register, the data window.
    std::uint32_t read(std::uint32_t offset) const;
    // What the write lets through: a level-triggered pin that is high and was held back.
    std::vector<Delivery> write(std::uint32_t offset, std::uint32_t value);
    // Pin `pin` goes high or low. An edge-triggered pin sends as it goes high, unless it is masked: then the
    // edge is lost, as the chip loses it.
    std::optional<Delivery> set(std::uint32_t pin, bool high);
    // A local APIC ended an interrupt of `vector`: level-triggered pins of that vector may send again.
    std::vector<Delivery> end_of_interrupt(std::uint8_t vector);

private:
    std::optional<Delivery> send(std::uint32_t pin);
    std::uint32_t indirect(std::uint32_t index) const;

    std::uint32_t                    index_ { 0 };
    std::uint32_t                    id_ { 0 };
    std::array<std::uint64_t, kPins> entries_ = [] {
        std::array<std::uint64_t, kPins> masked {};
        masked.fill(std::uint64_t{1} << 16);
        return masked;
    }();
    std::uint32_t                    high_ { 0 };    // the pins that are high
};

}  // namespace openhal::cpu

module :private;

namespace openhal::cpu {

namespace {

constexpr std::uint32_t kSelect = 0x00, kWindow = 0x10;
// Version 0x11, whose highest entry is 23: the version with no end-of-interrupt register of its own.
constexpr std::uint32_t kVersion = 0x11 | (IoApic::kPins - 1) << 16;
constexpr std::uint64_t kDeliveryStatus = 1u << 12, kRemoteIrr = 1u << 14, kLevel = 1u << 15, kMasked = 1u << 16;

}  // namespace

std::uint32_t IoApic::indirect(std::uint32_t index) const {
    if (index == 0x00 || index == 0x02) return id_;    // identification; the arbitration id follows it
    if (index == 0x01) return kVersion;
    if (index < 0x10 || index >= 0x10 + 2 * kPins) return 0;
    const auto entry = entries_[(index - 0x10) / 2];
    return static_cast<std::uint32_t>(index % 2 ? entry >> 32 : entry);
}

std::uint32_t IoApic::read(std::uint32_t offset) const {
    if (offset == kSelect) return index_;
    if (offset == kWindow) return indirect(index_);
    return 0;
}

std::vector<IoApic::Delivery> IoApic::write(std::uint32_t offset, std::uint32_t value) {
    if (offset == kSelect) index_ = value & 0xff;
    if (offset != kWindow) return {};
    if (index_ == 0x00) id_ = value & 0x0f000000;
    if (index_ < 0x10 || index_ >= 0x10 + 2 * kPins) return {};
    const std::uint32_t pin = (index_ - 0x10) / 2;
    auto& entry = entries_[pin];
    if (index_ % 2) entry = (entry & 0xffffffffu) | std::uint64_t{value & 0xff000000} << 32;
    else {
        // The delivery status and the remote IRR are the chip's. An entry made edge-triggered ends what a
        // level-triggered one waited for, which is how a kernel clears a stuck remote IRR on this version.
        constexpr std::uint64_t kChips = kDeliveryStatus | kRemoteIrr;
        entry = (entry & (0xffffffff00000000ull | kChips)) | (value & ~kChips & 0x1ffff);
        if (!(entry & kLevel)) entry &= ~kRemoteIrr;
    }
    std::vector<Delivery> out;
    if ((entry & kLevel) && (high_ & 1u << pin))
        if (const auto sent = send(pin)) out.push_back(*sent);
    return out;
}

std::optional<IoApic::Delivery> IoApic::send(std::uint32_t pin) {
    auto& entry = entries_[pin];
    const bool level = entry & kLevel;
    if (entry & kMasked || (level && entry & kRemoteIrr)) return std::nullopt;
    if (level) entry |= kRemoteIrr;
    return Delivery{.vector = static_cast<std::uint8_t>(entry),
                    .destination = static_cast<std::uint8_t>(entry >> 56),
                    .mode = static_cast<std::uint8_t>(entry >> 8 & 7),
                    .logical = (entry >> 11 & 1) != 0,
                    .level = level};
}

std::optional<IoApic::Delivery> IoApic::set(std::uint32_t pin, bool high) {
    if (pin >= kPins) return std::nullopt;
    const bool was = high_ & 1u << pin;
    high_ = high ? high_ | 1u << pin : high_ & ~(1u << pin);
    if (!high || (was && !(entries_[pin] & kLevel))) return std::nullopt;
    return send(pin);
}

std::vector<IoApic::Delivery> IoApic::end_of_interrupt(std::uint8_t vector) {
    std::vector<Delivery> out;
    for (std::uint32_t pin = 0; pin < kPins; ++pin) {
        auto& entry = entries_[pin];
        if (!(entry & kRemoteIrr) || static_cast<std::uint8_t>(entry) != vector) continue;
        entry &= ~kRemoteIrr;
        if (const auto sent = high_ & 1u << pin ? send(pin) : std::nullopt) out.push_back(*sent);
    }
    return out;
}

}  // namespace openhal::cpu
