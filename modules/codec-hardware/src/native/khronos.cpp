// The video hardware of Linux and Windows, by Vulkan.
module;
#include <vulkan/vulkan_core.h>
module openhal.codec.system;

import std;
import openhal.codec.vulkan;

namespace openhal::codec {

std::expected<std::unique_ptr<Backend>, std::string> hardware() { return by_vulkan(&vkGetInstanceProcAddr); }

}  // namespace openhal::codec
