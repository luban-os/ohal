// Where there is no hypervisor a provider here can use.
module openhal.cpu.hypervisor;

import std;
import openhal.cpu.provider;

namespace openhal::cpu::hypervisor {

std::expected<std::unique_ptr<provider::Host>, std::string> open() {
    return std::unexpected("processors are given on a Linux with KVM (x86_64 or arm64), on an x86_64 Windows with the Windows "
                           "Hypervisor Platform and on a Mac with Apple silicon and macOS 15 or later, only");
}

}  // namespace openhal::cpu::hypervisor
