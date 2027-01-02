// openhal.power.files: what the kernel of Linux says of it, which are files:
//
//   class/power_supply/<name>                            a battery, or what it is charged from
//   firmware/acpi/platform_profile                       how the firmware was asked to run the computer
//   devices/system/cpu/cpu0/cpufreq/energy_performance_preference    how the processor was
//
// A person's choice of a mode that saves (power-profiles-daemon, tuned, TLP) comes down to the last two.
export module openhal.power.files;

import std;
export import openhal.power.provider;

export namespace openhal::power {

// Beneath `root`, which is /sys.
Now by_files(const std::filesystem::path& root);

}  // namespace openhal::power

module :private;

namespace openhal::power {

namespace {

namespace fs = std::filesystem;

// One word, or nothing where it cannot be read.
std::string said(const fs::path& file) {
    std::ifstream in{file, std::ios::binary};
    std::string   all{std::istreambuf_iterator<char>{in}, {}};
    all.erase(std::min(all.find('\n'), all.size()));
    while (!all.empty() && (all.back() == ' ' || all.back() == '\0')) all.pop_back();
    return all;
}
std::optional<std::int64_t> number(const fs::path& file) {
    const auto   all = said(file);
    std::int64_t value = 0;
    const auto [end, why] = std::from_chars(all.data(), all.data() + all.size(), value);
    return why == std::errc{} && !all.empty() && end == all.data() + all.size() ? std::optional(value) : std::nullopt;
}

Does does_of(std::string_view status) {
    if (status == "Charging") return Does::charged;
    if (status == "Discharging") return Does::used;
    if (status == "Full" || status == "Not charging") return Does::kept;
    return Does::unknown;
}
Stands stands_of(std::string_view level) {
    if (level == "Critical") return Stands::critical;
    if (level == "Low") return Stands::low;
    if (level == "Normal" || level == "High" || level == "Full") return Stands::enough;
    return Stands::unknown;
}

// In how many seconds it is empty, or full: as the kernel says, or by what flows now. Energy is in µWh and power in µW, or charge in µAh and
// current in µA, which some drivers give a sign.
std::uint32_t left_of(const fs::path& battery, Does does) {
    if (does != Does::used && does != Does::charged) return 0;
    if (const auto stated = number(battery / (does == Does::used ? "time_to_empty_now" : "time_to_full_now")); stated && *stated > 0) return static_cast<std::uint32_t>(std::min<std::int64_t>(*stated, 1'000'000));
    for (const auto& [holds, flows] : {std::pair{"energy", "power_now"}, {"charge", "current_now"}}) {
        const auto now = number(battery / std::format("{}_now", holds)), full = number(battery / std::format("{}_full", holds)), flow = number(battery / flows);
        if (!now || !flow || *flow == 0 || (does == Does::charged && !full)) continue;
        const auto amount = does == Does::used ? *now : std::max<std::int64_t>(*full - *now, 0);
        return static_cast<std::uint32_t>(std::clamp<double>(static_cast<double>(amount) * 3600 / std::abs(static_cast<double>(*flow)), 0, 1'000'000));
    }
    return 0;
}

Known saves_by(const fs::path& root) {
    const auto machine = said(root / "firmware/acpi/platform_profile"), processor = said(root / "devices/system/cpu/cpu0/cpufreq/energy_performance_preference");
    if (machine == "low-power" || processor == "power") return Known::yes;
    return machine.empty() && processor.empty() ? Known::unknown : Known::no;
}

}  // namespace

Now by_files(const fs::path& root) {
    Now now{.supply = {.saves = saves_by(root)}};
    std::error_code why;
    std::vector<fs::path> all;
    for (fs::directory_iterator at{root / "class/power_supply", why}, end; !why && at != end; at.increment(why)) all.push_back(at->path());
    if (why) return now;
    std::ranges::sort(all);
    bool plugged = false, could_be = false;
    for (const auto& each : all) {
        const auto type = said(each / "type"), name = each.filename().string();
        const bool feeds = said(each / "scope") != "Device";
        if (type != "Battery" && type != "UPS") {
            if (feeds) could_be = true, plugged |= number(each / "online").value_or(0) != 0;
            continue;
        }
        if (number(each / "present") == 0) continue;    // a place for one
        Cell cell{.device = {.kind = Kind::Power, .id = name, .name = said(each / "model_name"), .vendor = said(each / "manufacturer")}};
        if (cell.device.name.empty()) cell.device.name = feeds ? "the battery" : name;
        if (feeds && type == "Battery") cell.device.traits.emplace("builtin", "1");
        cell.is.feeds  = feeds;
        cell.is.does   = does_of(said(each / "status"));
        if (const auto charge = number(each / "capacity"); charge && *charge >= 0 && *charge <= 100) cell.is.charge = static_cast<std::uint32_t>(*charge);
        cell.is.stands = stands_of(said(each / "capacity_level"));
        cell.is.left   = left_of(each, cell.is.does);
        now.cells.push_back(std::move(cell));
    }
    // What is plugged in says so; without that, what the batteries do; and where there is none the computer runs from outside.
    const auto own = [&](Does does) { return std::ranges::any_of(now.cells, [&](const Cell& c) { return c.is.feeds && c.is.does == does; }); };
    const bool any = std::ranges::any_of(now.cells, [](const Cell& c) { return c.is.feeds; });
    now.supply.outside = plugged || !any ? Known::yes : could_be || own(Does::used) ? Known::no : own(Does::charged) || own(Does::kept) ? Known::yes : Known::unknown;
    return now;
}

}  // namespace openhal::power
