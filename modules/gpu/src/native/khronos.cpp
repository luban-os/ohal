// Khronos' own loader, from the package index (`compat.vulkan`): one for every system it has a driver on.
module;
#include <vulkan/vulkan_core.h>
module openhal.gpu.loader;

import std;

namespace openhal::gpu {

std::expected<PFN_vkGetInstanceProcAddr, std::string> loader() { return &vkGetInstanceProcAddr; }

}  // namespace openhal::gpu
