// A target the package index has no loader for.
module;
#include <vulkan/vulkan_core.h>
module openhal.gpu.loader;

import std;

namespace openhal::gpu {

std::expected<PFN_vkGetInstanceProcAddr, std::string> loader() {
    return std::unexpected("this provider was built without Vulkan's loader, which its package index does not have for this system");
}

}  // namespace openhal::gpu
