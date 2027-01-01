// Which cards there are, and what each does.
module;
#include <vulkan/vulkan_core.h>
module openhal.codec.vulkan;

import std;

namespace openhal::codec {

std::unique_ptr<Profile> Profile::of(const card::Card& card, Way way, std::uint32_t kind) {
    auto p = std::make_unique<Profile>();
    const bool halved = kind == kind::halved || kind == kind::deep, deep = kind == kind::deep || kind == kind::deep_full;
    const auto operation = way == Way::encodes ? VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR : VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR;
    if ((card.does & operation) == 0) return nullptr;
    const auto named = !halved ? STD_VIDEO_H265_PROFILE_IDC_FORMAT_RANGE_EXTENSIONS : deep ? STD_VIDEO_H265_PROFILE_IDC_MAIN_10 : STD_VIDEO_H265_PROFILE_IDC_MAIN;
    p->hint    = {.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_USAGE_INFO_KHR, .videoUsageHints = VK_VIDEO_ENCODE_USAGE_STREAMING_BIT_KHR, .videoContentHints = VK_VIDEO_ENCODE_CONTENT_DESKTOP_BIT_KHR,
                  .tuningMode = VK_VIDEO_ENCODE_TUNING_MODE_ULTRA_LOW_LATENCY_KHR};
    p->encodes = {.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_PROFILE_INFO_KHR, .pNext = &p->hint, .stdProfileIdc = named};
    p->decodes = {.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_PROFILE_INFO_KHR, .stdProfileIdc = named};
    const VkVideoComponentBitDepthFlagsKHR depth = deep ? VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR : VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
    p->profile = {.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR, .pNext = way == Way::encodes ? static_cast<const void*>(&p->encodes) : &p->decodes, .videoCodecOperation = operation,
                  .chromaSubsampling = static_cast<VkVideoChromaSubsamplingFlagsKHR>(halved ? VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR : VK_VIDEO_CHROMA_SUBSAMPLING_444_BIT_KHR), .lumaBitDepth = depth, .chromaBitDepth = depth};
    p->list    = {.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR, .profileCount = 1, .pProfiles = &p->profile};
    p->format  = halved ? (deep ? VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16 : VK_FORMAT_G8_B8R8_2PLANE_420_UNORM)
                        : (deep ? VK_FORMAT_G10X6_B10X6R10X6_2PLANE_444_UNORM_3PACK16 : VK_FORMAT_G8_B8R8_2PLANE_444_UNORM);
    VkVideoDecodeH265CapabilitiesKHR older{.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_CAPABILITIES_KHR};
    p->newer   = {.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_CAPABILITIES_KHR};
    p->encoder = {.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_CAPABILITIES_KHR, .pNext = &p->newer};
    p->decoder = {.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_CAPABILITIES_KHR, .pNext = &older};
    p->can     = {.sType = VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR, .pNext = way == Way::encodes ? static_cast<void*>(&p->encoder) : &p->decoder};
    // A card that does not know how to hurry may do it all the same.
    const auto asked = [&] { return card.vk.vkGetPhysicalDeviceVideoCapabilitiesKHR(card.physical, &p->profile, &p->can) == VK_SUCCESS; };
    if (!asked() && !(p->hint.tuningMode = VK_VIDEO_ENCODE_TUNING_MODE_LOW_LATENCY_KHR, way == Way::encodes && asked()) && !(p->encodes.pNext = nullptr, way == Way::encodes && asked())) return nullptr;
    p->decoder.pNext = nullptr;
    const auto usage = way == Way::encodes ? VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR | VK_IMAGE_USAGE_TRANSFER_DST_BIT : VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    const VkPhysicalDeviceVideoFormatInfoKHR want{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_FORMAT_INFO_KHR, .pNext = &p->list, .imageUsage = static_cast<VkImageUsageFlags>(usage)};
    std::uint32_t n = 0;
    if (card.vk.vkGetPhysicalDeviceVideoFormatPropertiesKHR(card.physical, &want, &n, nullptr) != VK_SUCCESS) return nullptr;
    std::vector<VkVideoFormatPropertiesKHR> formats(n, {.sType = VK_STRUCTURE_TYPE_VIDEO_FORMAT_PROPERTIES_KHR});
    card.vk.vkGetPhysicalDeviceVideoFormatPropertiesKHR(card.physical, &want, &n, formats.data());
    return std::ranges::contains(formats, p->format, &VkVideoFormatPropertiesKHR::format) ? std::move(p) : nullptr;
}

namespace {

class Hardware final : public Backend {
public:
    explicit Hardware(std::vector<card::Cards> cards) : cards_{std::move(cards)} {}
    std::vector<Codec> codecs() override {
        std::vector<Codec> out;
        for (std::size_t i = 0; i < cards_.size(); ++i) {
            const auto& is = cards_[i]->is;
            constexpr std::array<std::pair<std::uint32_t, std::string_view>, 4> kMakers{{{0x10de, "nvidia"}, {0x1002, "amd"}, {0x8086, "intel"}, {0x5143, "qualcomm"}}};
            const auto maker = std::ranges::find(kMakers, is.vendorID, &std::pair<std::uint32_t, std::string_view>::first);
            Codec one{.device = {.kind = Kind::Codec, .id = std::format("vulkan-{}", i), .name = is.deviceName, .vendor = maker == kMakers.end() ? std::string{} : std::string{maker->second}}};
            for (const auto way : {Way::encodes, Way::decodes}) {
                Can can{.form = std::string{form::hevc}, .way = way, .kinds = 0, .hardware = true};
                for (const auto kind : {kind::halved, kind::full, kind::deep, kind::deep_full})
                    if (const auto p = Profile::of(*cards_[i], way, kind)) {
                        can.width  = can.kinds == 0 ? p->can.maxCodedExtent.width : std::min(can.width, p->can.maxCodedExtent.width);
                        can.height = can.kinds == 0 ? p->can.maxCodedExtent.height : std::min(can.height, p->can.maxCodedExtent.height);
                        can.kinds |= kind;
                    }
                if (can.kinds != 0) one.can.push_back(std::move(can));
            }
            if (!one.can.empty()) out.push_back(std::move(one));
        }
        return out;
    }
    std::expected<std::unique_ptr<Coder>, std::string> open(const std::string& of, const Open& as, Answers answers) override {
        try {
            const auto& card = cards_.at(static_cast<std::size_t>(std::stoul(of.substr(std::string_view{"vulkan-"}.size()))));
            auto profile = Profile::of(*card, as.way, as.kind);
            if (!profile) return std::unexpected("the card does not code such pictures");
            return as.way == Way::encodes ? encoder(card, std::move(profile), as, std::move(answers)) : decoder(card, std::move(profile), as, std::move(answers));
        } catch (const card::Failed& failed) {
            return std::unexpected(failed.what());
        }
    }

private:
    std::vector<card::Cards> cards_;
};

}  // namespace

std::expected<std::unique_ptr<Backend>, std::string> by_vulkan(PFN_vkGetInstanceProcAddr loader) {
    return card::Card::all(loader).transform([](std::vector<card::Cards> cards) -> std::unique_ptr<Backend> { return std::make_unique<Hardware>(std::move(cards)); });
}

}  // namespace openhal::codec
