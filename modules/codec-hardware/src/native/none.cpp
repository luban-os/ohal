// Where the index has no loader of Vulkan (Linux on arm64).
module openhal.codec.system;

import std;

namespace openhal::codec {

std::expected<std::unique_ptr<Backend>, std::string> hardware() { return std::unexpected("this program was built without Vulkan, by which the hardware of this system is reached"); }

}  // namespace openhal::codec
