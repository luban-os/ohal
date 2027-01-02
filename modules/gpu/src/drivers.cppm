// openhal.gpu.drivers: which drivers of a system are for cards it does not have. Vulkan's loader loads every driver that is installed, and a
// distribution of Linux installs Mesa's for every card there is: each costs every program its time and its memory.
export module openhal.gpu.drivers;

import std;

export namespace openhal::gpu {

// Whose cards a computer has: the vendors as the PCI bus names them, and `kBoard` for a card beside the processor, on no bus.
using Vendors = std::set<std::string, std::less<>>;
inline constexpr std::string_view kBoard = "board";

// The manifests of the drivers that are for none of these cards, as VK_LOADER_DRIVERS_DISABLE lists them; those that draw by the
// processor are for a computer without a card. A driver that is not known here is not among them. Nothing where no card is known.
std::string for_other_cards(const Vendors& there);

}  // namespace openhal::gpu

module :private;

namespace openhal::gpu {

namespace {

struct Driver {
    std::string_view manifest, vendor;    // without a vendor it draws by the processor
};
constexpr Driver kDrivers[] {
    {"intel_*", "0x8086"},  {"radeon*", "0x1002"},    {"amd*", "0x1002"},   {"nvidia*", "0x10de"},  {"nouveau*", "0x10de"},
    {"virtio*", "0x1af4"},  {"gfxstream*", "0x1af4"}, {"asahi*", kBoard},   {"panfrost*", kBoard},  {"freedreno*", kBoard},
    {"broadcom*", kBoard},  {"powervr*", kBoard},     {"lvp*", ""},         {"*swiftshader*", ""},
};
static_assert(std::size(kDrivers) <= 16, "the loader reads no more");

}  // namespace

std::string for_other_cards(const Vendors& there) {
    std::string out;
    if (std::ranges::none_of(kDrivers, [&](const Driver& d) { return there.contains(d.vendor); })) return out;
    for (const auto& d : kDrivers)
        if (!there.contains(d.vendor)) out.append(out.empty() ? "" : ",").append(d.manifest);
    return out;
}

}  // namespace openhal::gpu
