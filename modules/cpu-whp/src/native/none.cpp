// Where there is no Windows Hypervisor Platform.
module openhal.cpu.whp;

import std;
import openhal.cpu.provider;

namespace openhal::cpu::whp::native {

std::expected<std::unique_ptr<provider::Host>, std::string> open_host() {
    return std::unexpected("this provider gives processors on an x86_64 Windows with the Windows Hypervisor Platform only");
}

}  // namespace openhal::cpu::whp::native
