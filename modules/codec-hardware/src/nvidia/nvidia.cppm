// openhal.codec.nvidia: H.265 encoded by NVIDIA's own interface (NVENC), which comes with its driver and is looked for when the program
// runs. By Vulkan the same units take three times as long for a picture of 3840 by 2160, and they can be told here which pictures a
// receiver lost.
export module openhal.codec.nvidia;

import std;
export import openhal.codec.provider;

export namespace openhal::codec {

std::expected<std::unique_ptr<Backend>, std::string> by_nvidia();

}  // namespace openhal::codec
