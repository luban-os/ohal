// openhal.codec.vulkan: video by a graphics card's own units, by Vulkan's extensions for it: one code for the cards of every maker, on
// Linux and on Windows. Pictures are changed into planes by the card too, from the memory they lie in.
module;
#include <vulkan/vulkan_core.h>
export module openhal.codec.vulkan;

import std;
export import openhal.codec.provider;
import openhal.codec.card;

export namespace openhal::codec {

std::expected<std::unique_ptr<Backend>, std::string> by_vulkan(PFN_vkGetInstanceProcAddr loader);

}  // namespace openhal::codec

namespace openhal::codec {

// What a direction takes of pictures of a kind: as Vulkan names them, and the most the card does.
struct Profile {
    VkVideoEncodeUsageInfoKHR       hint {};
    VkVideoEncodeH265ProfileInfoKHR encodes {};
    VkVideoDecodeH265ProfileInfoKHR decodes {};
    VkVideoProfileInfoKHR           profile {};
    VkVideoProfileListInfoKHR       list {};
    VkFormat                        format {};
    VkVideoCapabilitiesKHR          can {};
    VkVideoEncodeCapabilitiesKHR    encoder {};
    VkVideoEncodeH265CapabilitiesKHR newer {};
    VkVideoDecodeCapabilitiesKHR    decoder {};

    // None where the card does not do it.
    static std::unique_ptr<Profile> of(const card::Card& card, Way way, std::uint32_t kind);
};

std::unique_ptr<Coder> encoder(card::Cards card, std::unique_ptr<Profile> profile, const Open& as, Answers answers);
std::unique_ptr<Coder> decoder(card::Cards card, std::unique_ptr<Profile> profile, const Open& as, Answers answers);

}  // namespace openhal::codec
