// openhal.cpu.hvf: a machine's processors from Apple's Hypervisor.framework, given over a connection
// (openhal 0.6 §9).
//
// The conversation is `openhal.cpu.provider`'s; this is the framework beneath it (src/native/macos.cpp), with
// what an exit of a processor asks (`openhal.cpu.hvf.guest`). Elsewhere no machine is given.
export module openhal.cpu.hvf;

import std;
import openhal.cpu.provider;

export namespace openhal::cpu::hvf {

// Serves one machine over the message connection `connection` (openkal.conn's handle) until the machine
// has ended and the connection is closed. The provider program's exit status.
//
// The calling program is signed with the entitlement com.apple.security.hypervisor. Once the machine is
// made it enters a sandbox that allows nothing: it opens no file, reaches no network and starts no program.
int serve(std::uintptr_t connection);

}  // namespace openhal::cpu::hvf

// What one system's unit (src/native/) provides.
namespace openhal::cpu::hvf::native {

std::expected<std::unique_ptr<provider::Host>, std::string> open_host();

}  // namespace openhal::cpu::hvf::native

module :private;

namespace openhal::cpu::hvf {

int serve(std::uintptr_t connection) { return provider::serve(connection, &native::open_host); }

}  // namespace openhal::cpu::hvf
