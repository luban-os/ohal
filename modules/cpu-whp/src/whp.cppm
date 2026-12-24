// openhal.cpu.whp: a machine's processors from the Windows Hypervisor Platform, given over a connection
// (openhal 0.6 §9).
//
// The conversation is `openhal.cpu.provider`'s; this is the platform beneath it (src/native/windows.cpp),
// with what a PC has and the platform does not (`openhal.cpu.whp.pc`). Elsewhere no machine is given.
export module openhal.cpu.whp;

import std;
import openhal.cpu.provider;

export namespace openhal::cpu::whp {

// Serves one machine over the message connection `connection` (openkal.conn's handle) until the machine
// has ended and the connection is closed. The provider program's exit status.
//
// The calling process gives up what rights this system lets a running program give up. Before a machine is
// asked for it can start no program: it is in a job of its own that holds one. Once the machine is made it
// writes no file of the user's and no setting: its integrity is lowered to the low level, and no extension
// or remote image is loaded into it. What this system cannot take from a running program it keeps: it can
// read what the user can read, and reach the network. (The memory file arrives before the integrity is
// lowered, because a program of low integrity takes no handle from the one that started it.)
int serve(std::uintptr_t connection);

}  // namespace openhal::cpu::whp

// What one system's unit (src/native/) provides.
namespace openhal::cpu::whp::native {

std::expected<std::unique_ptr<provider::Host>, std::string> open_host();

}  // namespace openhal::cpu::whp::native

module :private;

namespace openhal::cpu::whp {

int serve(std::uintptr_t connection) { return provider::serve(connection, &native::open_host); }

}  // namespace openhal::cpu::whp
