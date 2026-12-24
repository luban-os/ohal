// openhal.cpu.provider's shared registers: where one may lie, and what of an access is answered with it.
import std;
import mcpplibs.mtest;
import openhal.cpu;
import openhal.cpu.provider;

using namespace mcpplibs::mtest;
using namespace openhal::cpu;

// A shared register is a word of the registers' memory: its offset is a multiple of four and leaves four
// bytes. A processor reads it as one word, at its address.
UTest Registers__ASharedRegisterIsAWholeWordOfTheRegisters{"Registers.ASharedRegisterIsAWholeWordOfTheRegisters", tag{"cpu"},
    clause{"HAL-CPU-PROCESSORS"}, [] {
    std::vector<std::uint32_t> words(16, 0);
    provider::Registers registers;
    registers.at(std::as_writable_bytes(std::span(words)));
    constexpr std::uint64_t kSize = 64;
    const auto named = [&](std::uint64_t offset) {
        return registers.share({.address = 0x1000 + offset, .kind = RegisterKind::read, .offset = static_cast<std::uint32_t>(offset)}).has_value();
    };
    expect(named(0) && named(4) && named(kSize - 4)) << "the last word";
    expect(!named(kSize - 3) && !named(1) && !named(2)) << "not a multiple of four";
    expect(!named(kSize)) << "one past the last";
    expect(!named(0xfffffffcu)) << "no sum may wrap";

    words[15] = 0x01020304;
    std::uint64_t value = 0;
    expect(registers.answer(0x1000 + kSize - 4, 4, false, value) && value == 0x01020304u);
    expect(!registers.answer(0x1000 + kSize - 4, 8, false, value)) << "an access of another size is the machine's";
    expect(!registers.answer(0x1000 + kSize - 4, 2, false, value));
    expect(!registers.answer(0x1000 + kSize - 2, 4, false, value)) << "and one at another address";
    expect(!registers.answer(0x1000 + kSize - 4, 4, true, value)) << "a register that is read is not written here";

    // Memory too small for a word holds no register.
    std::array<std::byte, 3> three{};
    provider::Registers none;
    none.at(three);
    expect(!none.share({.address = 0x1000, .kind = RegisterKind::read, .offset = 0}).has_value());
}};
