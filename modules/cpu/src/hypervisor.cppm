// openhal.cpu.hypervisor: the hypervisor of the system this runs on, as the processors of one machine.
//
// What a machine asks of its processors is `provider::Host` (openhal.cpu.provider), the same on every system. One unit
// beneath src/native/ answers it for each: KVM (kvm/), the Windows Hypervisor Platform (whp/) and Apple's
// Hypervisor.framework (hvf/), which mcpp.toml chooses. Where there is none of them, none.cpp says so.
export module openhal.cpu.hypervisor;

import std;
import openhal.cpu.provider;

export namespace openhal::cpu::hypervisor {

// Opens it, and gives up the rights of the calling process that no machine needs; making the machine (`Host::create`)
// gives up the rest. What that is differs by system, and is said where the unit does it and in docs/processors.md.
// For the provider program, and for whoever gives processors in a process of its own making. The error says why no
// machine can be given here.
std::expected<std::unique_ptr<provider::Host>, std::string> open();

}  // namespace openhal::cpu::hypervisor
