// openhal.cpu.pit: the 8254 timer and port 0x61, for a hypervisor that has none: three channels with their
// modes and latches, channel 2 with its gate and its output in port 0x61. The time is given to it, in
// nanoseconds that only rise, so that it is a function of its input.
export module openhal.cpu.pit;

import std;

export namespace openhal::cpu {

class Pit {
public:
    static constexpr std::uint16_t kCounter0 = 0x40, kControl = 0x43, kPortB = 0x61;
    static constexpr std::uint64_t kHertz = 1193182;

    static bool has(std::uint16_t port) { return (port >= kCounter0 && port <= kControl) || port == kPortB; }

    Pit() { channels_[0].gate = channels_[1].gate = true; }    // on a PC only channel 2's gate is a port's

    std::uint8_t read(std::uint16_t port, std::uint64_t now);
    void write(std::uint16_t port, std::uint8_t value, std::uint64_t now);
    // When channel 0's output next goes high after `after` -- the machine's line 0 -- or never.
    std::optional<std::uint64_t> next_tick(std::uint64_t after) const;

private:
    struct Channel {
        std::uint8_t  mode { 0 };
        std::uint8_t  access { 3 };              // 1 the low byte, 2 the high, 3 both
        bool          bcd { false };
        bool          gate { false };
        bool          counting { false };        // a count was loaded, and in modes 1 and 5 triggered
        bool          loaded { false };          // a count was written since the control word
        bool          write_high { false };      // the next write is the high byte
        bool          read_high { false };
        std::uint8_t  low { 0 };                 // the low byte written, waiting for the high one
        std::uint32_t reload { 0x10000 };
        std::uint64_t start { 0 };               // the tick the count began at
        std::uint64_t held { 0 };                // the ticks counted, while the gate holds them (modes 0, 4)
        std::optional<std::uint16_t> latched;
        std::optional<std::uint8_t>  status;
    };

    static std::uint64_t ticks(std::uint64_t ns) { return ns / 1'000'000'000 * kHertz + ns % 1'000'000'000 * kHertz / 1'000'000'000; }
    static std::uint64_t elapsed(const Channel& c, std::uint64_t tick);
    static std::uint16_t count(const Channel& c, std::uint64_t tick);
    static bool output(const Channel& c, std::uint64_t tick);
    static void control(Channel& c, std::uint8_t value, std::uint64_t tick);
    static void load(Channel& c, std::uint16_t value, std::uint64_t tick);
    static void gate(Channel& c, bool high, std::uint64_t tick);
    void read_back(std::uint8_t value, std::uint64_t tick);

    std::array<Channel, 3> channels_;
    bool                   speaker_ { false };
};

}  // namespace openhal::cpu

module :private;

namespace openhal::cpu {

namespace {

std::uint32_t binary(std::uint16_t bcd) {
    return (bcd & 15) + 10 * (bcd >> 4 & 15) + 100 * (bcd >> 8 & 15) + 1000 * (bcd >> 12 & 15);
}
std::uint16_t decimal(std::uint32_t n) {
    return static_cast<std::uint16_t>(n % 10 | n / 10 % 10 << 4 | n / 100 % 10 << 8 | n / 1000 % 10 << 12);
}
bool periodic(std::uint8_t mode) { return mode == 2 || mode == 3; }
bool triggered(std::uint8_t mode) { return mode == 1 || mode == 5; }    // counting begins at the gate's rise

}  // namespace

std::uint64_t Pit::elapsed(const Channel& c, std::uint64_t tick) {
    if (!c.counting) return 0;
    if (!c.gate && !triggered(c.mode)) return c.held;
    return tick - c.start;
}

std::uint16_t Pit::count(const Channel& c, std::uint64_t tick) {
    const std::uint64_t n = c.reload, e = elapsed(c, tick), base = c.bcd ? 10000 : 0x10000;
    std::uint64_t value = 0;
    if (!c.counting) value = n;
    else if (c.mode == 2) value = n - e % n;
    else if (c.mode == 3) value = n - 2 * e % n;    // by two, twice through in one period
    else value = (n + base - e % base) % base;     // on past zero
    value %= base;
    return c.bcd ? decimal(static_cast<std::uint32_t>(value)) : static_cast<std::uint16_t>(value);
}

bool Pit::output(const Channel& c, std::uint64_t tick) {
    const std::uint64_t n = c.reload, e = elapsed(c, tick);
    if (!c.counting) return c.mode != 0;    // mode 0's output is low from its control word on
    if (c.mode == 0) return e >= n;
    if (c.mode == 1) return e >= n;
    if (c.mode == 2) return !c.gate || e % n != n - 1;
    if (c.mode == 3) return !c.gate || e % n < (n + 1) / 2;
    return e != n;    // 4 and 5: one tick low at the end
}

void Pit::control(Channel& c, std::uint8_t value, std::uint64_t tick) {
    const std::uint8_t access = value >> 4 & 3;
    if (access == 0) {
        if (!c.latched) c.latched = count(c, tick);    // held until it was read
        return;
    }
    c.access = access;
    c.mode = value >> 1 & 7;
    if (c.mode > 5) c.mode -= 4;    // 6 and 7 are 2 and 3
    c.bcd = value & 1;
    c.counting = c.loaded = c.write_high = c.read_high = false;
    c.latched.reset();
    c.status.reset();
}

void Pit::load(Channel& c, std::uint16_t value, std::uint64_t tick) {
    const std::uint32_t n = c.bcd ? binary(value) : value;
    c.reload = n ? n : (c.bcd ? 10000 : 0x10000);
    c.loaded = true;
    if (triggered(c.mode)) return;
    c.counting = true;
    c.start = tick;
    c.held = 0;
}

void Pit::gate(Channel& c, bool high, std::uint64_t tick) {
    if (high == c.gate) return;
    if (!high) {
        c.held = elapsed(c, tick);
        c.gate = false;
        return;
    }
    c.gate = true;
    if (triggered(c.mode) && c.loaded) {
        c.counting = true;
        c.start = tick;
    } else if (periodic(c.mode)) c.start = tick;    // a rise begins the period again
    else c.start = tick - c.held;                   // and modes 0 and 4 go on
}

void Pit::read_back(std::uint8_t value, std::uint64_t tick) {
    for (std::size_t i = 0; i < channels_.size(); ++i) {
        auto& c = channels_[i];
        if (!(value & 2u << i)) continue;
        if (!(value & 0x20) && !c.latched) c.latched = count(c, tick);
        if (!(value & 0x10) && !c.status)
            c.status = static_cast<std::uint8_t>((output(c, tick) ? 0x80 : 0) | (c.loaded ? 0 : 0x40) | c.access << 4 | c.mode << 1
                                                 | (c.bcd ? 1 : 0));
    }
}

void Pit::write(std::uint16_t port, std::uint8_t value, std::uint64_t now) {
    const auto tick = ticks(now);
    if (port == kPortB) {
        speaker_ = value & 2;
        gate(channels_[2], value & 1, tick);
        return;
    }
    if (port == kControl) {
        if (value >> 6 == 3) read_back(value, tick);
        else control(channels_[value >> 6], value, tick);
        return;
    }
    if (port < kCounter0 || port > kControl) return;
    auto& c = channels_[port - kCounter0];
    if (c.access == 1) return load(c, value, tick);
    if (c.access == 2) return load(c, static_cast<std::uint16_t>(value << 8), tick);
    if (!std::exchange(c.write_high, !c.write_high)) {
        c.low = value;
        if (c.mode == 0) c.counting = false;    // mode 0 stops counting at the first byte
        return;
    }
    load(c, static_cast<std::uint16_t>(c.low | value << 8), tick);
}

std::uint8_t Pit::read(std::uint16_t port, std::uint64_t now) {
    const auto tick = ticks(now);
    if (port == kPortB) {
        // Bit 4 is the refresh request, which changes every 15085 ns and is counted by code that waits.
        const auto& c = channels_[2];
        return static_cast<std::uint8_t>((c.gate ? 1 : 0) | (speaker_ ? 2 : 0) | (now / 15085 % 2 ? 0x10 : 0)
                                         | (output(c, tick) ? 0x20 : 0));
    }
    if (port < kCounter0 || port >= kControl) return 0;
    auto& c = channels_[port - kCounter0];
    if (c.status) return *std::exchange(c.status, std::nullopt);
    const std::uint16_t value = c.latched ? *c.latched : count(c, tick);
    const bool high = c.access == 2 || (c.access == 3 && c.read_high);
    if (c.access == 3) c.read_high = !c.read_high;
    if (c.access != 3 || high) c.latched.reset();
    return static_cast<std::uint8_t>(high ? value >> 8 : value);
}

std::optional<std::uint64_t> Pit::next_tick(std::uint64_t after) const {
    const auto& c = channels_[0];
    if (!c.counting || !c.gate || triggered(c.mode)) return std::nullopt;
    const std::uint64_t n = c.reload, done = ticks(after) >= c.start ? ticks(after) - c.start : 0;
    std::uint64_t rise = 0;
    if (periodic(c.mode)) rise = (done / n + 1) * n;
    else rise = c.mode == 0 ? n : n + 1;    // once
    if (rise <= done) return std::nullopt;
    // The first nanosecond whose tick is the rise's.
    const std::uint64_t tick = c.start + rise;
    return tick / kHertz * 1'000'000'000 + (tick % kHertz * 1'000'000'000 + kHertz - 1) / kHertz;
}

}  // namespace openhal::cpu
