// Linux: whose cards are there, as the kernel says, and what Vulkan's loader is told by its environment.
module;
#include <stdlib.h>
module openhal.gpu.loader;

import std;
import openhal.gpu.drivers;

namespace openhal::gpu {

namespace {

constexpr const char* kLeftOut = "VK_LOADER_DRIVERS_DISABLE";
bool left_out { false };

std::string word_of(const std::filesystem::path& file) {
    std::string word;
    std::ifstream(file) >> word;
    return word;
}

Vendors vendors() {
    Vendors         out;
    std::error_code none;
    for (const auto& device : std::filesystem::directory_iterator("/sys/bus/pci/devices", none))
        if (word_of(device.path() / "class").starts_with("0x03")) out.insert(word_of(device.path() / "vendor"));
    for (const auto& card : std::filesystem::directory_iterator("/sys/class/drm", none))
        if (card.path().filename().string().starts_with("renderD") && !std::filesystem::exists(card.path() / "device/vendor", none)) out.emplace(kBoard);
    out.erase("");
    return out;
}

}  // namespace

void leave_out_drivers() {
    for (const auto* said : {"VK_DRIVER_FILES", "VK_ICD_FILENAMES", "VK_ADD_DRIVER_FILES", "VK_LOADER_DRIVERS_SELECT", kLeftOut})
        if (std::getenv(said)) return;
    if (const auto others = for_other_cards(vendors()); !others.empty()) left_out = setenv(kLeftOut, others.c_str(), 1) == 0;
}

bool take_all_drivers() {
    if (!std::exchange(left_out, false)) return false;
    unsetenv(kLeftOut);
    return true;
}

}  // namespace openhal::gpu
