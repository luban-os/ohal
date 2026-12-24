// openhal.cpu.kvm.arch: what one architecture makes of KVM's machine; a unit for each (x86_64.cpp, aarch64.cpp).
// Descriptors are KVM's.
export module openhal.cpu.kvm.arch;

import std;
import openhal.cpu;

export namespace openhal::cpu::kvm::arch {

struct Machine {
    std::uint32_t                                 audit { 0 };    // what seccomp calls the architecture
    std::uint32_t                                 lines { 0 };    // the interrupt lines of §8.4
    std::uint32_t                                 most_processors { 0 };
    std::vector<Mode>                             modes;
    std::vector<std::pair<int, std::string_view>> capabilities;    // extensions it needs besides
};
Machine machine();

// The interrupt controller and timer of a machine, before its processors; a descriptor `finish` is given, or -1.
std::expected<int, std::string> make_controllers(int vm, std::uint32_t processors);
// Processor `index`, and where it is the first its initial state.
std::expected<void, std::string> make_processor(int kvm, int vm, int processor, std::uint32_t index, const Start& start);
// After the processors are made.
std::expected<void, std::string> finish(int controllers);

}  // namespace openhal::cpu::kvm::arch
