// What a computer runs by, on Windows: the system's own sum of its batteries, and its word that it is other.
module;

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <cstdlib>    // before the next, which would have it within its extern "C"
#include <windows.h>
#include <powrprof.h>
#include <powersetting.h>

module openhal.power.system;

import std;

namespace openhal::power {

namespace {

// By their numbers, which not every header has: what is asked about, and that a function of ours is called (DEVICE_NOTIFY_CALLBACK and its
// parameters).
constexpr GUID kSupply {0x5d3e9a59, 0xe9d5, 0x4b00, {0xa6, 0xbd, 0xff, 0x34, 0xff, 0x51, 0x65, 0x48}},
               kCharge {0xa7ad8041, 0xb45a, 0x4cae, {0x87, 0xa3, 0xee, 0xcb, 0xb4, 0x68, 0xa9, 0xe1}},
               kSaves {0xe00958c0, 0xc213, 0x4ace, {0xac, 0x77, 0xfe, 0xcc, 0xed, 0x2e, 0xee, 0xa5}};
constexpr DWORD kCalls = 2;
struct Calls {
    ULONG (CALLBACK* callback)(PVOID context, ULONG type, PVOID setting);
    PVOID context;
};

constexpr BYTE kLow = 2, kCritical = 4, kCharging = 8, kNone = 128, kUnknown = 255;

class Settings {
public:
    explicit Settings(std::function<void()> woken) : woken_{std::move(woken)} {
        // What is registered is called once at once, with what is now.
        Calls to{[](PVOID self, ULONG, PVOID) -> ULONG { return static_cast<Settings*>(self)->woken_(), 0; }, this};
        for (const auto* setting : {&kSupply, &kCharge, &kSaves}) {
            HPOWERNOTIFY one = nullptr;
            if (PowerSettingRegisterNotification(setting, kCalls, &to, &one) == ERROR_SUCCESS) all_.push_back(one);
        }
    }
    ~Settings() { for (const auto one : all_) PowerSettingUnregisterNotification(one); }
    Settings(const Settings&) = delete;
    Settings& operator=(const Settings&) = delete;

private:
    std::function<void()>     woken_;
    std::vector<HPOWERNOTIFY> all_;
};

class System final : public Backend {
public:
    Now now() override {
        Now                 now;
        SYSTEM_POWER_STATUS is{};
        if (!GetSystemPowerStatus(&is)) return now;
        now.supply = {is.ACLineStatus == 1 ? Known::yes : is.ACLineStatus == 0 ? Known::no : Known::unknown, is.SystemStatusFlag == 1 ? Known::yes : Known::no};
        if (is.BatteryFlag == kUnknown || (is.BatteryFlag & kNone) != 0) return now;
        Cell cell{.device = {.kind = Kind::Power, .id = "0", .name = "the battery", .traits = {{"builtin", "1"}}}};
        cell.is.feeds = true;
        cell.is.does  = (is.BatteryFlag & kCharging) != 0 ? Does::charged : is.ACLineStatus == 0 ? Does::used : is.ACLineStatus == 1 ? Does::kept : Does::unknown;
        if (is.BatteryLifePercent <= 100) cell.is.charge = is.BatteryLifePercent;
        cell.is.stands = (is.BatteryFlag & kCritical) != 0 ? Stands::critical : (is.BatteryFlag & kLow) != 0 ? Stands::low : Stands::enough;
        if (cell.is.does == Does::used && is.BatteryLifeTime != static_cast<DWORD>(-1)) cell.is.left = is.BatteryLifeTime;
        now.cells.push_back(std::move(cell));
        return now;
    }
    std::shared_ptr<void> tells(std::function<void()> woken) override { return std::make_shared<Settings>(std::move(woken)); }
};

}  // namespace

std::unique_ptr<Backend> by_system() { return std::make_unique<System>(); }

}  // namespace openhal::power
