// What an exit of a processor on Apple silicon asks, and what a trapped access leaves in the registers.
import std;
import mcpplibs.mtest;
import openhal.cpu.arm64;
import openhal.cpu.hvf.guest;

using namespace mcpplibs::mtest;
namespace hvf = openhal::cpu::hvf;

namespace {

struct Processor {
    std::array<std::uint64_t, 31> registers {};
    int                           advanced { 0 };
    std::uint64_t x(std::uint32_t n) const { return registers.at(n); }
    void set_x(std::uint32_t n, std::uint64_t value) { registers.at(n) = value; }
    void advance() { ++advanced; }
};

// A data abort's syndrome: ISV, the size's exponent, sign, the register, 64 bits, write.
constexpr std::uint64_t abort(std::uint32_t size, std::uint32_t reg, bool write, bool sign = false, bool wide = true) {
    return std::uint64_t{0x24} << 26 | 1ull << 25 | 1ull << 24 | std::uint64_t{size} << 22 | std::uint64_t{sign} << 21
           | std::uint64_t{reg} << 16 | std::uint64_t{wide} << 15 | std::uint64_t{write} << 6 | 0x07;
}

}  // namespace

UTest CpuHvf__AStoreAndALoadAreCarriedOut{"CpuHvf.AStoreAndALoadAreCarriedOut", tag{"cpu"}, clause{"HAL-CPU-PARTS"}, [] {
    Processor p;
    p.registers[3] = 0x1122334455667788;
    const auto store = hvf::trapped(abort(2, 3, true), 0xd0000100);
    expect(fatal(std::holds_alternative<hvf::DataAccess>(store)));
    std::uint64_t address = 0, value = 0;
    hvf::carry(p, std::get<hvf::DataAccess>(store), [&](std::uint64_t at, std::uint32_t size, bool write, std::uint64_t& v) {
        expect(eq(size, 4u));
        expect(write);
        address = at;
        value = v;
    });
    expect(eq(address, std::uint64_t{0xd0000100}));
    expect(eq(value, std::uint64_t{0x55667788}));    // a word of the register
    // A signed byte into all of x5.
    const auto load = hvf::trapped(abort(0, 5, false, true), 0xd0000104);
    hvf::carry(p, std::get<hvf::DataAccess>(load), [](std::uint64_t, std::uint32_t, bool, std::uint64_t& v) { v = 0x80; });
    expect(eq(p.registers[5], std::uint64_t{0xffffffffffffff80}));
    expect(eq(p.advanced, 2));
}};

UTest CpuHvf__TheZeroRegisterIsNeitherReadNorWritten{"CpuHvf.TheZeroRegisterIsNeitherReadNorWritten", tag{"cpu"}, clause{"HAL-CPU-PARTS"}, [] {
    Processor p;
    std::uint64_t value = 1;
    hvf::carry(p, std::get<hvf::DataAccess>(hvf::trapped(abort(3, 31, true), 8)),
               [&](std::uint64_t, std::uint32_t, bool, std::uint64_t& v) { value = v; });
    expect(eq(value, std::uint64_t{0}));
    hvf::carry(p, std::get<hvf::DataAccess>(hvf::trapped(abort(3, 31, false), 8)),
               [](std::uint64_t, std::uint32_t, bool, std::uint64_t& v) { v = 7; });
    expect(std::ranges::all_of(p.registers, [](std::uint64_t r) { return r == 0; }));
    expect(eq(p.advanced, 2));
}};

UTest CpuHvf__TheOtherExits{"CpuHvf.TheOtherExits", tag{"cpu"}, clause{"HAL-CPU-PARTS"}, [] {
    expect(std::holds_alternative<hvf::Hypercall>(hvf::trapped(std::uint64_t{0x16} << 26, 0)));
    expect(std::holds_alternative<hvf::SecureCall>(hvf::trapped(std::uint64_t{0x17} << 26, 0)));
    const auto wfi = hvf::trapped(std::uint64_t{0x01} << 26, 0), wfe = hvf::trapped(std::uint64_t{0x01} << 26 | 1, 0);
    expect(std::holds_alternative<hvf::Wait>(wfi) && !std::get<hvf::Wait>(wfi).event);
    expect(std::holds_alternative<hvf::Wait>(wfe) && std::get<hvf::Wait>(wfe).event);
    // A load with no description (ISV clear) and a fetch from no memory end the machine, saying why.
    expect(std::holds_alternative<hvf::Unanswered>(hvf::trapped(std::uint64_t{0x24} << 26, 0x40)));
    expect(std::holds_alternative<hvf::Unanswered>(hvf::trapped(std::uint64_t{0x20} << 26, 0x40)));
}};

UTest CpuHvf__ASystemRegisterNotKnownReadsAsZeroAndIsSaidOnce{"CpuHvf.ASystemRegisterNotKnownReadsAsZeroAndIsSaidOnce", tag{"cpu"},
    clause{"HAL-CPU-PARTS"}, [] {
    // mrs x7, S3_3_C9_C12_0
    const std::uint64_t read = std::uint64_t{0x18} << 26 | 3ull << 20 | 0ull << 17 | 3ull << 14 | 9ull << 10 | 7ull << 5 | 12ull << 1 | 1;
    const auto exit = hvf::trapped(read, 0);
    expect(fatal(std::holds_alternative<hvf::SystemAccess>(exit)));
    Processor p;
    p.registers[7] = 9;
    hvf::carry(p, std::get<hvf::SystemAccess>(exit));
    expect(eq(p.registers[7], std::uint64_t{0}));
    expect(eq(p.advanced, 1));
    hvf::Noted noted;
    expect(noted.first(std::get<hvf::SystemAccess>(exit).reg));
    expect(!noted.first(std::get<hvf::SystemAccess>(exit).reg));
}};
