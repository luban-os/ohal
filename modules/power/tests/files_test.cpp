// What the kernel of Linux says in files, read from a tree of them that is made here (HAL-POWER-FILES).
import std;
import mcpplibs.mtest;
import openhal.power.files;

using namespace mcpplibs::mtest;
using namespace openhal;
using namespace openhal::power;

namespace {

namespace fs = std::filesystem;

// A /sys of its own.
struct Tree {
    fs::path root { fs::temp_directory_path() / std::format("openhal-power-{}", std::chrono::steady_clock::now().time_since_epoch().count()) };
    Tree() { fs::create_directories(root / "class/power_supply"); }
    ~Tree() { fs::remove_all(root); }
    void file(const fs::path& name, std::string_view says) const {
        fs::create_directories((root / name).parent_path());
        std::ofstream{root / name, std::ios::binary} << says << '\n';
    }
    void supply(std::string_view name, std::initializer_list<std::pair<std::string_view, std::string_view>> says) const {
        for (const auto& [what, value] : says) file(fs::path{"class/power_supply"} / name / what, value);
    }
    Now now() const { return by_files(root); }
};

}  // namespace

UTest Files__AComputerWithoutABatteryRunsFromOutside{"Files.AComputerWithoutABatteryRunsFromOutside", tag{"power"}, clause{"HAL-POWER-FILES"}, [] {
    const Tree tree;
    expect(tree.now().supply == Supply{Known::yes, Known::unknown}) << "it says nothing of saving";
    expect(tree.now().cells.empty());
    // Where nothing can be read nothing is known, and it is not said that there is none.
    expect(by_files(tree.root / "nowhere").supply == Supply{});
}};

UTest Files__AComputerOfItsBattery{"Files.AComputerOfItsBattery", tag{"power"}, clause{"HAL-POWER-FILES"}, [] {
    const Tree tree;
    tree.supply("AC", {{"type", "Mains"}, {"online", "0"}});
    tree.supply("BAT0", {{"type", "Battery"}, {"present", "1"}, {"status", "Discharging"}, {"capacity", "42"}, {"capacity_level", "Normal"}, {"energy_now", "20000000"}, {"energy_full", "48000000"},
                         {"power_now", "10000000"}, {"model_name", "5B10W"}, {"manufacturer", "LGC"}});
    auto now = tree.now();
    expect(now.supply.outside == Known::no);
    expect(fatal(now.cells.size() == 1u));
    expect(now.cells[0].is == Battery{0, true, Does::used, 42, 7200, Stands::enough}) << "twenty watt hours at ten watts are two hours";
    expect(now.cells[0].device.id == "BAT0" && now.cells[0].device.name == "5B10W" && now.cells[0].device.traits.at("builtin") == "1");

    // Plugged in: the time is until it is full, and a driver may say the current with a sign.
    tree.supply("AC", {{"online", "1"}});
    tree.supply("BAT0", {{"status", "Charging"}, {"power_now", "-14000000"}});
    now = tree.now();
    expect(now.supply.outside == Known::yes && now.cells[0].is == Battery{0, true, Does::charged, 42, 7200, Stands::enough});
    tree.supply("BAT0", {{"status", "Not charging"}, {"capacity", "80"}});
    expect(tree.now().cells[0].is == Battery{0, true, Does::kept, 80, 0, Stands::enough}) << "the system stops before it is full";
    tree.supply("BAT0", {{"time_to_empty_now", "300"}, {"status", "Discharging"}, {"capacity_level", "Critical"}, {"capacity", "3"}});
    expect(tree.now().cells[0].is == Battery{0, true, Does::used, 3, 300, Stands::critical}) << "the kernel's own reckoning goes before";
}};

UTest Files__WhatIsNotSaidIsNotKnown{"Files.WhatIsNotSaidIsNotKnown", tag{"power"}, clause{"HAL-POWER-FILES"}, [] {
    const Tree tree;
    tree.supply("BAT0", {{"type", "Battery"}});
    auto now = tree.now();
    expect(now.supply == Supply{});
    expect(fatal(now.cells.size() == 1u));
    expect(now.cells[0].is == Battery{0, true}) << "a battery that says nothing";
    // No charger is listed: what the battery does says it.
    tree.supply("BAT0", {{"status", "Discharging"}, {"capacity", "a lot"}});
    now = tree.now();
    expect(now.supply.outside == Known::no && now.cells[0].is.charge == Battery::kNotKnown);
    tree.supply("BAT0", {{"status", "Full"}});
    expect(tree.now().supply.outside == Known::yes);
    tree.supply("BAT0", {{"present", "0"}});
    expect(tree.now().cells.empty() && tree.now().supply.outside == Known::yes) << "a place for a battery is none";
}};

UTest Files__AMouseIsNotWhatTheComputerRunsBy{"Files.AMouseIsNotWhatTheComputerRunsBy", tag{"power"}, clause{"HAL-POWER-FILES"}, [] {
    const Tree tree;
    tree.supply("hidpp_battery_0", {{"type", "Battery"}, {"scope", "Device"}, {"status", "Discharging"}, {"capacity_level", "Low"}, {"model_name", "MX Master 3"}});
    tree.supply("dock", {{"type", "USB"}, {"scope", "Device"}, {"online", "0"}});
    const auto now = tree.now();
    expect(now.supply.outside == Known::yes) << "the computer has no battery";
    expect(fatal(now.cells.size() == 1u));
    expect(now.cells[0].is == Battery{0, false, Does::used, Battery::kNotKnown, 0, Stands::low} && !now.cells[0].device.traits.contains("builtin"));
}};

UTest Files__AModeThatSavesIsSaidByEither{"Files.AModeThatSavesIsSaidByEither", tag{"power"}, clause{"HAL-POWER-FILES"}, [] {
    const Tree tree;
    constexpr std::string_view kMachine = "firmware/acpi/platform_profile", kProcessor = "devices/system/cpu/cpu0/cpufreq/energy_performance_preference";
    for (const auto& [machine, processor, saves] : {std::tuple{"", "balance_performance", Known::no}, {"", "power", Known::yes}, {"low-power", "balance_power", Known::yes}, {"balanced", "balance_power", Known::no}}) {
        if (!std::string_view{machine}.empty()) tree.file(kMachine, machine);
        tree.file(kProcessor, processor);
        expect(tree.now().supply.saves == saves) << machine << processor;
    }
}};
