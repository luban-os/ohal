// openhal.cpu.kvm: a machine's processors from KVM, given over a connection (openhal 0.6 §9).
//
// The conversation is `openhal.cpu.provider`'s; this is KVM beneath it, one unit per system (src/native/).
export module openhal.cpu.kvm;

import std;
import openhal.cpu.provider;

export namespace openhal::cpu::kvm {

// Serves one machine over the message connection `connection` (openkal.conn's handle) until the machine
// has ended and the connection is closed. The provider program's exit status.
//
// The calling process keeps only what the machine needs: after the hypervisor is opened it can open no
// file and reach no network, and after the processors are made it can make no other system call of weight.
int serve(std::uintptr_t connection);

}  // namespace openhal::cpu::kvm

// What one system's unit (src/native/) provides.
namespace openhal::cpu::kvm::native {

// Opens the hypervisor and gives up every other right.
std::expected<std::unique_ptr<provider::Host>, std::string> open_host();

}  // namespace openhal::cpu::kvm::native

module :private;

namespace openhal::cpu::kvm {

int serve(std::uintptr_t connection) { return provider::serve(connection, &native::open_host); }

}  // namespace openhal::cpu::kvm
