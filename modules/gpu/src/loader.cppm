// openhal.gpu.loader: Vulkan's loader, which finds the drivers of this system. mcpp.toml says where it comes from.
module;
#include <vulkan/vulkan_core.h>
export module openhal.gpu.loader;

import std;

export namespace openhal::gpu {

// The function all others are asked of by their names, or why there is none here.
std::expected<PFN_vkGetInstanceProcAddr, std::string> loader();

// For a process that is the provider alone, before its first instance: the drivers of cards this computer does not have are left
// out, and those that draw by the processor where it has a card. Each that is loaded costs every program its time and its memory.
// What the environment says of drivers goes before.
void leave_out_drivers();
// Takes them all again, for a computer whose card has no driver. False where none was left out.
bool take_all_drivers();

}  // namespace openhal::gpu
