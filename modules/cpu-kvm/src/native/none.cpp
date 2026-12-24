// Where there is no KVM to use.
module openhal.cpu.kvm;

import std;
import openhal.cpu.provider;

namespace openhal::cpu::kvm::native {

std::expected<std::unique_ptr<provider::Host>, std::string> open_host() {
    return std::unexpected("this provider gives processors on a Linux with KVM, x86_64 or arm64, only");
}

}  // namespace openhal::cpu::kvm::native
