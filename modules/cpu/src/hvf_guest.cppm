// openhal.cpu.hvf.guest: what an exit of a processor on Apple silicon asks of the provider, and how a
// trapped load or store is carried out in the processor's registers. No system header, so that it is tested
// on every system.
export module openhal.cpu.hvf.guest;

import std;
import openhal.cpu.arm64;

export namespace openhal::cpu::hvf {

// The registers of a processor as the exits need them.
template <class V>
concept Registers = requires(V& v, const V& read, std::uint32_t n, std::uint64_t value) {
    { read.x(n) } -> std::convertible_to<std::uint64_t>;    // x0 to x30
    v.set_x(n, value);
    v.advance();    // the program counter moves past the instruction that trapped
};

struct DataAccess { arm64::Access access; std::uint64_t address; };
struct Hypercall {};                  // an `hvc`: PSCI. The program counter is already past it.
struct SecureCall {};                 // an `smc`: there is no secure world; answered "not supported"
struct Wait { bool event; };          // `wfi`, or `wfe` where `event`
struct SystemAccess { arm64::SystemRegister reg; };    // an `mrs` or `msr` the framework does not take
struct Unanswered { std::string why; };    // the machine cannot go on
using Trapped = std::variant<DataAccess, Hypercall, SecureCall, Wait, SystemAccess, Unanswered>;

// What the exception of syndrome `syndrome` at guest physical address `address` asks.
Trapped trapped(std::uint64_t syndrome, std::uint64_t address);

// A load or a store: `device(address, size, write, value)` answers it; `value` is what is stored, or becomes
// what is loaded. Register 31 is the zero register.
template <Registers V, class F>
void carry(V& registers, const DataAccess& data, F&& device) {
    const auto& a = data.access;
    std::uint64_t value = a.write && a.reg < 31 ? arm64::stored(a, registers.x(a.reg)) : 0;
    device(data.address, a.size, a.write, value);
    if (!a.write && a.reg < 31) registers.set_x(a.reg, arm64::loaded(a, value));
    registers.advance();
}

// A system register the framework does not know reads as zero and is written to no effect.
template <Registers V>
void carry(V& registers, const SystemAccess& system) {
    if (system.reg.read && system.reg.reg < 31) registers.set_x(system.reg.reg, 0);
    registers.advance();
}

// The first of each system register that was answered so, to be said once.
class Noted {
public:
    bool first(const arm64::SystemRegister& r) {
        const std::lock_guard lock(mutex_);
        return seen_.insert(r.op0 << 16 | r.op1 << 12 | r.crn << 8 | r.crm << 4 | r.op2).second;
    }

private:
    std::mutex              mutex_;
    std::set<std::uint32_t> seen_;
};

}  // namespace openhal::cpu::hvf

module :private;

namespace openhal::cpu::hvf {

Trapped trapped(std::uint64_t syndrome, std::uint64_t address) {
    switch (arm64::trap_of(syndrome)) {
        case arm64::Trap::data_abort:
            if (const auto access = arm64::access_of(syndrome)) return DataAccess{*access, address};
            return Unanswered{std::format("an access at {:#x} that the processor does not describe (syndrome {:#x})", address, syndrome)};
        case arm64::Trap::hvc:             return Hypercall{};
        case arm64::Trap::smc:             return SecureCall{};
        case arm64::Trap::wait:            return Wait{(syndrome & 1) != 0};
        case arm64::Trap::system_register: return SystemAccess{arm64::system_register_of(syndrome)};
        case arm64::Trap::instruction_abort:
            return Unanswered{std::format("an instruction was fetched from {:#x}, which holds no memory", address)};
        default: return Unanswered{std::format("an exception the provider does not answer (syndrome {:#x})", syndrome)};
    }
}

}  // namespace openhal::cpu::hvf
