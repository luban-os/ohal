// PSCI as a kernel uses it, and what a trap's syndrome says.
import std;
import mcpplibs.mtest;
import openhal.cpu.arm64;

using namespace mcpplibs::mtest;
namespace arm64 = openhal::cpu::arm64;
using Action = arm64::Psci::Action;

namespace {

constexpr std::uint64_t kVersion = 0x84000000, kCpuOff = 0x84000002, kCpuOn = 0xc4000003, kAffinityInfo = 0xc4000004,
                        kMigrateInfoType = 0x84000006, kSystemOff = 0x84000008, kSystemReset = 0x84000009, kFeatures = 0x8400000a,
                        kSmcccVersion = 0x80000000;
constexpr std::uint64_t negative(int n) { return static_cast<std::uint64_t>(std::int64_t{-n}); }
constexpr std::uint64_t kNotSupported = negative(1), kInvalid = negative(2), kAlreadyOn = negative(4), kOnPending = negative(5);

}  // namespace

UTest Psci__ItSaysWhatItOffers{"Psci.ItSaysWhatItOffers", tag{"cpu"}, clause{"HAL-CPU-PARTS"}, [] {
    arm64::Psci psci{2};
    const auto call = [&](std::uint64_t function, std::uint64_t x1 = 0) { return psci.call(0, function, x1, 0, 0).result; };
    expect(eq(call(kVersion), 0x10000u));
    expect(eq(call(kSmcccVersion), 0x10001u));
    expect(eq(call(kMigrateInfoType), 2u));
    for (const auto function : {kVersion, kCpuOff, kCpuOn, std::uint64_t{0x84000003}, kAffinityInfo, kSystemOff, kSystemReset,
                                kFeatures, kSmcccVersion})
        expect(eq(call(kFeatures, function), 0u)) << function;
    // CPU_SUSPEND, a vendor's call, the 64-bit form of a 32-bit call.
    for (const auto function : {std::uint64_t{0x84000001}, std::uint64_t{0x86000000}, std::uint64_t{0xc4000000}}) {
        expect(eq(call(function), kNotSupported)) << function;
        expect(eq(call(kFeatures, function), kNotSupported)) << function;
    }
}};

UTest Psci__ProcessorsAreTurnedOnAndOff{"Psci.ProcessorsAreTurnedOnAndOff", tag{"cpu"}, clause{"HAL-CPU-PARTS"}, [] {
    arm64::Psci psci{18};
    const auto info = [&](std::uint64_t target) { return psci.call(0, kAffinityInfo, target, 0, 0).result; };
    expect(eq(info(0), 0u));
    expect(eq(info(1), 1u));
    // Processor 17 is the second of the second group.
    expect(eq(arm64::affinity(17), 0x101u));
    const auto start = psci.call(0, kCpuOn, 0x101, 0x40080000, 7);
    expect(start.action == Action::start);
    expect(eq(start.result, 0u));
    expect(eq(start.processor, 17u));
    expect(eq(start.entry, 0x40080000u));
    expect(eq(start.context, 7u));
    expect(eq(info(0x101), 2u));
    expect(eq(psci.call(0, kCpuOn, 0x101, 0, 0).result, kOnPending));
    psci.started(17);
    expect(eq(info(0x101), 0u));
    expect(psci.on(17));
    expect(eq(psci.call(0, kCpuOn, 0x101, 0, 0).result, kAlreadyOn));
    expect(psci.call(17, kCpuOff, 0, 0, 0).action == Action::off);
    expect(!psci.on(17));
    expect(eq(info(0x101), 1u));
    // No such processor; and the 32-bit form takes the low halves.
    expect(eq(psci.call(0, kCpuOn, 0x200, 0, 0).result, kInvalid));
    expect(eq(psci.call(0, 0x84000003, 0xffffffff00000001, 0xffffffff00001000, 0).entry, 0x1000u));
    expect(eq(psci.call(0, kAffinityInfo, 0, 1, 0).result, kInvalid));
}};

UTest Psci__TheMachinesEnd{"Psci.TheMachinesEnd", tag{"cpu"}, clause{"HAL-CPU-PARTS"}, [] {
    arm64::Psci psci{1};
    expect(psci.call(0, kSystemOff, 0, 0, 0).action == Action::power_off);
    expect(psci.call(0, kSystemReset, 0, 0, 0).action == Action::reset);
}};

UTest Arm64__ADataAbortSaysWhatWasDone{"Arm64.ADataAbortSaysWhatWasDone", tag{"cpu"}, clause{"HAL-CPU-PARTS"}, [] {
    const auto abort = [](std::uint64_t iss) { return std::uint64_t{0x24} << 26 | 1u << 25 | iss; };
    constexpr std::uint64_t kValid = 1u << 24;
    // str w3: four bytes from register 3.
    const auto store = arm64::access_of(abort(kValid | 2u << 22 | 3u << 16 | 1u << 6));
    expect(fatal(store.has_value()));
    expect(eq(store->size, 4u));
    expect(eq(store->reg, 3u));
    expect(store->write);
    expect(eq(arm64::stored(*store, 0x1122334455667788), 0x55667788u));
    // ldrsb x30: a byte, signed, into all of the register; and into its low half.
    const auto load = arm64::access_of(abort(kValid | 1u << 21 | 30u << 16 | 1u << 15));
    expect(fatal(load.has_value()));
    expect(eq(load->size, 1u));
    expect(!load->write);
    expect(eq(arm64::loaded(*load, 0x80), 0xffffffffffffff80u));
    auto narrow = *load;
    narrow.wide = false;
    expect(eq(arm64::loaded(narrow, 0x80), 0xffffff80u));
    narrow.sign = false;
    expect(eq(arm64::loaded(narrow, 0x1180), 0x80u));
    // ldr x0: eight bytes as they are.
    const auto whole = arm64::access_of(abort(kValid | 3u << 22 | 1u << 15));
    expect(fatal(whole.has_value()));
    expect(eq(arm64::loaded(*whole, ~0ull), ~0ull));
    // Nothing is said without ISV, of a cache operation, of a table walk, or of another trap.
    expect(!arm64::access_of(abort(2u << 22)).has_value());
    expect(!arm64::access_of(abort(kValid | 1u << 8)).has_value());
    expect(!arm64::access_of(abort(kValid | 1u << 7)).has_value());
    expect(!arm64::access_of(std::uint64_t{0x16} << 26 | kValid).has_value());
    expect(arm64::trap_of(std::uint64_t{0x16} << 26) == arm64::Trap::hvc);
}};

UTest Arm64__ATrappedSystemRegisterIsNamed{"Arm64.ATrappedSystemRegisterIsNamed", tag{"cpu"}, clause{"HAL-CPU-PARTS"}, [] {
    // mrs x5, MDSCR_EL1 (op0 2, op1 0, CRn 0, CRm 2, op2 2).
    const std::uint64_t syndrome = std::uint64_t{0x18} << 26 | 2u << 20 | 2u << 17 | 0u << 14 | 0u << 10 | 5u << 5 | 2u << 1 | 1u;
    const auto reg = arm64::system_register_of(syndrome);
    expect(eq(reg.op0, 2u));
    expect(eq(reg.op1, 0u));
    expect(eq(reg.crn, 0u));
    expect(eq(reg.crm, 2u));
    expect(eq(reg.op2, 2u));
    expect(eq(reg.reg, 5u));
    expect(reg.read);
}};
