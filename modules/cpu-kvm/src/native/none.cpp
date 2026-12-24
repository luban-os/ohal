// Where there is no KVM to use.
module openhal.cpu.kvm;

import std;
import openhal.cpu.provider;

namespace openhal::cpu::kvm::native {

std::expected<std::unique_ptr<provider::Host>, std::string> open_host() {
    return std::unexpected("this provider gives processors on an x86_64 Linux with KVM only");
}

}  // namespace openhal::cpu::kvm::native
