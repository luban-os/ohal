// The video hardware of Linux and Windows: by Vulkan, and NVIDIA's encoder by its own interface.
module;
#include <vulkan/vulkan_core.h>
module openhal.codec.system;

import std;
import openhal.codec.nvidia;
import openhal.codec.vulkan;

namespace openhal::codec {

std::expected<std::unique_ptr<Backend>, std::string> hardware() {
    std::vector<std::unique_ptr<Backend>> all;
    if (auto own = by_nvidia()) all.push_back(*std::move(own));    // the first of those that can is taken
    auto common = by_vulkan(&vkGetInstanceProcAddr);
    if (common) all.push_back(*std::move(common));
    if (all.empty()) return std::unexpected(common.error());
    return several(std::move(all));
}

}  // namespace openhal::codec
