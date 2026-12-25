// openhal.gpu.loader: Vulkan's loader, which finds the drivers of this system. mcpp.toml says where it comes from.
module;
#include <vulkan/vulkan_core.h>
export module openhal.gpu.loader;

import std;

export namespace openhal::gpu {

// The function all others are asked of by their names, or why there is none here.
std::expected<PFN_vkGetInstanceProcAddr, std::string> loader();

}  // namespace openhal::gpu
