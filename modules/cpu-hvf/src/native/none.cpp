// Where there is no Hypervisor.framework of Apple silicon.
module openhal.cpu.hvf;

import std;
import openhal.cpu.provider;

namespace openhal::cpu::hvf::native {

std::expected<std::unique_ptr<provider::Host>, std::string> open_host() {
    return std::unexpected("this provider gives processors on a Mac with Apple silicon, macOS 15 or later, only");
}

}  // namespace openhal::cpu::hvf::native
