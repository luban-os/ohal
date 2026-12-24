// openhal.cpu.kvm: a machine's processors from KVM, given over a connection (openhal 0.6 §9).
//
// The conversation is `openhal.cpu.provider`'s; this is KVM beneath it (src/native/): one unit for Linux,
// and one for each architecture's machine.
export module openhal.cpu.kvm;

import std;
import openhal.cpu;
import openhal.cpu.provider;

export namespace openhal::cpu::kvm {

// Serves one machine over the message connection `connection` (openkal.conn's handle) until the machine
// has ended and the connection is closed. The provider program's exit status.
//
// The calling process keeps only what the machine needs, as `open` and the host's `create` say.
int serve(std::uintptr_t connection);

// What `serve` does first, for whoever runs a provider in a process of its own making: opens the hypervisor
// and gives up the rights of the calling thread, and of the threads it starts, that no machine needs. From
// here on it has no descriptor but the three streams and the hypervisor's, can open no file, start no
// program and, from Linux 6.7, open no TCP connection; once the host's `create` returned, no thread of the
// process can make a system call but those that run processors and carry messages: no socket, and no signal
// to another process. The error says why no machine can be given here.
std::expected<std::unique_ptr<provider::Host>, std::string> open();

}  // namespace openhal::cpu::kvm

// What one system's unit (src/native/) provides.
namespace openhal::cpu::kvm::native {

// Opens the hypervisor and gives up every other right.
std::expected<std::unique_ptr<provider::Host>, std::string> open_host();

}  // namespace openhal::cpu::kvm::native

// What an architecture's unit provides to KVM's: its machine. Descriptors are KVM's.
namespace openhal::cpu::kvm::native::arch {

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

}  // namespace openhal::cpu::kvm::native::arch

module :private;

namespace openhal::cpu::kvm {

int serve(std::uintptr_t connection) { return provider::serve(connection, &open); }

std::expected<std::unique_ptr<provider::Host>, std::string> open() { return native::open_host(); }

}  // namespace openhal::cpu::kvm
