// openhal.cpu.arm64: what a provider on arm64 answers in software where the hypervisor gives an exit and
// no more: PSCI 1.0 by `hvc` (ARM DEN0022), and what a trap's syndrome (ESR_EL2) says was done.
export module openhal.cpu.arm64;

import std;

export namespace openhal::cpu::arm64 {

// Processor n's affinity (MPIDR_EL1), as KVM and a GICv3 number them: sixteen to a group.
constexpr std::uint64_t affinity(std::uint32_t processor) {
    return std::uint64_t{processor % 16} | std::uint64_t{processor / 16} << 8;
}

// PSCI's state of a machine's processors. The first is on; the others wait to be turned on.
class Psci {
public:
    enum class Action { none, start, off, power_off, reset };
    struct Outcome {
        std::uint64_t result { 0 };       // x0 for the caller
        Action        action { Action::none };
        std::uint32_t processor { 0 };    // `start`: which, at `entry` with `context` in x0, in EL1 with the MMU off
        std::uint64_t entry { 0 };
        std::uint64_t context { 0 };
    };

    explicit Psci(std::uint32_t processors) : states_(processors, State::off) {
        if (!states_.empty()) states_.front() = State::on;
    }

    // An `hvc` of processor `caller`: x0 to x3.
    Outcome call(std::uint32_t caller, std::uint64_t x0, std::uint64_t x1, std::uint64_t x2, std::uint64_t x3);
    // The processor `start` named has begun.
    void started(std::uint32_t processor);
    bool on(std::uint32_t processor) const { return processor < states_.size() && states_[processor] != State::off; }

private:
    enum class State : std::uint8_t { on, off, pending };    // AFFINITY_INFO's numbers
    std::optional<std::uint32_t> named(std::uint64_t target) const;

    std::vector<State> states_;
};

// The class of a trap (ESR_EL2 bits 31 to 26).
enum class Trap : std::uint8_t { unknown = 0x00, wait = 0x01, hvc = 0x16, smc = 0x17, system_register = 0x18, instruction_abort = 0x20, data_abort = 0x24 };
constexpr Trap trap_of(std::uint64_t syndrome) { return static_cast<Trap>(syndrome >> 26 & 0x3f); }

// A load or a store a data abort stopped.
struct Access {
    std::uint32_t size { 0 };          // 1, 2, 4 or 8 bytes
    std::uint32_t reg { 0 };           // the register read or written; 31 is the zero register
    bool          write { false };
    bool          sign { false };      // a load extends the sign
    bool          wide { false };      // into all 64 bits of the register
};
// Nothing where the syndrome does not say what was done (ISV clear: a pair, a write-back, a cache operation).
std::optional<Access> access_of(std::uint64_t syndrome);
// What a load of `value` leaves in the register.
std::uint64_t loaded(const Access& access, std::uint64_t value);
// What a store takes of the register's value.
constexpr std::uint64_t stored(const Access& access, std::uint64_t value) {
    return access.size >= 8 ? value : value & ((std::uint64_t{1} << 8 * access.size) - 1);
}

// An `mrs` or `msr` that was trapped.
struct SystemRegister {
    std::uint32_t op0 { 0 }, op1 { 0 }, crn { 0 }, crm { 0 }, op2 { 0 };
    std::uint32_t reg { 0 };
    bool          read { false };
};
SystemRegister system_register_of(std::uint64_t syndrome);

}  // namespace openhal::cpu::arm64

module :private;

namespace openhal::cpu::arm64 {

namespace {

// Function numbers, of the 32-bit convention; bit 30 makes each the 64-bit one.
constexpr std::uint32_t kSmcccVersion = 0x80000000, kVersion = 0x84000000, kCpuOff = 0x84000002, kCpuOn = 0x84000003,
                        kAffinityInfo = 0x84000004, kMigrateInfoType = 0x84000006, kSystemOff = 0x84000008,
                        kSystemReset = 0x84000009, kFeatures = 0x8400000a, k64 = 0x40000000;

constexpr std::uint64_t signed_result(std::int32_t value) { return static_cast<std::uint64_t>(std::int64_t{value}); }
constexpr std::uint64_t kNotSupported = signed_result(-1), kInvalidParameters = signed_result(-2),
                        kAlreadyOn = signed_result(-4), kOnPending = signed_result(-5);
constexpr std::uint64_t kNoMigration = 2;    // MIGRATE_INFO_TYPE: nothing that would need to move

bool offered(std::uint32_t function) {
    constexpr std::array kWith64{kCpuOn, kAffinityInfo};
    constexpr std::array kOnly32{kSmcccVersion, kVersion, kCpuOff, kMigrateInfoType, kSystemOff, kSystemReset, kFeatures};
    return std::ranges::contains(kOnly32, function) || std::ranges::contains(kWith64, function & ~k64);
}

}  // namespace

std::optional<std::uint32_t> Psci::named(std::uint64_t target) const {
    for (std::uint32_t i = 0; i < states_.size(); ++i)
        if (affinity(i) == target) return i;
    return std::nullopt;
}

Psci::Outcome Psci::call(std::uint32_t caller, std::uint64_t x0, std::uint64_t x1, std::uint64_t x2, std::uint64_t x3) {
    const auto function = static_cast<std::uint32_t>(x0);
    if (!offered(function)) return {.result = kNotSupported};
    // The 32-bit convention's arguments are the low halves of the registers.
    if (!(function & k64)) x1 &= 0xffffffffu, x2 &= 0xffffffffu, x3 &= 0xffffffffu;
    switch (function & ~k64) {
        case kSmcccVersion:    return {.result = 0x10001};
        case kVersion:         return {.result = 0x10000};    // PSCI 1.0
        case kFeatures:        return {.result = offered(static_cast<std::uint32_t>(x1)) ? 0 : kNotSupported};
        case kMigrateInfoType: return {.result = kNoMigration};
        case kSystemOff:       return {.action = Action::power_off};
        case kSystemReset:     return {.action = Action::reset};
        case kCpuOff:
            if (caller < states_.size()) states_[caller] = State::off;
            return {.action = Action::off};
        default: break;
    }
    const auto target = named(x1 & 0xff00ffffffull);
    if (!target) return {.result = kInvalidParameters};
    if ((function & ~k64) == kAffinityInfo)
        return {.result = x2 == 0 ? static_cast<std::uint64_t>(states_[*target]) : kInvalidParameters};
    if (states_[*target] == State::on) return {.result = kAlreadyOn};
    if (states_[*target] == State::pending) return {.result = kOnPending};
    states_[*target] = State::pending;
    return {.action = Action::start, .processor = *target, .entry = x2, .context = x3};
}

void Psci::started(std::uint32_t processor) {
    if (processor < states_.size() && states_[processor] == State::pending) states_[processor] = State::on;
}

std::optional<Access> access_of(std::uint64_t syndrome) {
    const bool valid = syndrome >> 24 & 1, cache = syndrome >> 8 & 1, walk = syndrome >> 7 & 1;
    if (trap_of(syndrome) != Trap::data_abort || !valid || cache || walk) return std::nullopt;
    return Access{.size = 1u << (syndrome >> 22 & 3),
                  .reg = static_cast<std::uint32_t>(syndrome >> 16 & 31),
                  .write = (syndrome >> 6 & 1) != 0,
                  .sign = (syndrome >> 21 & 1) != 0,
                  .wide = (syndrome >> 15 & 1) != 0};
}

std::uint64_t loaded(const Access& access, std::uint64_t value) {
    value = stored(access, value);
    const std::uint32_t bits = 8 * access.size;
    if (access.sign && bits < 64 && value >> (bits - 1) & 1) value |= ~0ull << bits;
    return access.wide ? value : value & 0xffffffffu;
}

SystemRegister system_register_of(std::uint64_t syndrome) {
    const auto field = [syndrome](int from, std::uint32_t mask) { return static_cast<std::uint32_t>(syndrome >> from) & mask; };
    return {.op0 = field(20, 3), .op1 = field(14, 7), .crn = field(10, 15), .crm = field(1, 15), .op2 = field(17, 7),
            .reg = field(5, 31), .read = field(0, 1) != 0};
}

}  // namespace openhal::cpu::arm64
