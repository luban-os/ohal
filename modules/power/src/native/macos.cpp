// What a computer runs by, on macOS: IOKit's power sources, and the mode that saves as Foundation says it.
module;

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/ps/IOPSKeys.h>
#include <IOKit/ps/IOPowerSources.h>
#include <objc/message.h>
#include <objc/runtime.h>

module openhal.power.system;

import std;

namespace openhal::power {

namespace {

struct Releases { void operator()(const void* one) const { if (one) CFRelease(one); } };
template <class T> using Own = std::unique_ptr<std::remove_pointer_t<T>, Releases>;

std::string words(CFDictionaryRef of, const char* key) {
    const Own<CFStringRef> name{CFStringCreateWithCString(nullptr, key, kCFStringEncodingUTF8)};
    const auto value = CFDictionaryGetValue(of, name.get());
    char       out[256] {};
    if (value && CFGetTypeID(value) == CFStringGetTypeID()) CFStringGetCString(static_cast<CFStringRef>(value), out, sizeof out, kCFStringEncodingUTF8);
    return out;
}
std::optional<int> number(CFDictionaryRef of, const char* key) {
    const Own<CFStringRef> name{CFStringCreateWithCString(nullptr, key, kCFStringEncodingUTF8)};
    const auto value = CFDictionaryGetValue(of, name.get());
    int        out   = 0;
    if (value && CFGetTypeID(value) == CFBooleanGetTypeID()) return CFBooleanGetValue(static_cast<CFBooleanRef>(value)) ? 1 : 0;
    return value && CFGetTypeID(value) == CFNumberGetTypeID() && CFNumberGetValue(static_cast<CFNumberRef>(value), kCFNumberIntType, &out) ? std::optional(out) : std::nullopt;
}

// [[NSProcessInfo processInfo] isLowPowerModeEnabled], from macOS 12 on.
Known saves() {
    const auto of = objc_getClass("NSProcessInfo");
    if (!of) return Known::unknown;
    const auto info = reinterpret_cast<id (*)(Class, SEL)>(objc_msgSend)(of, sel_registerName("processInfo"));
    const auto asks = sel_registerName("isLowPowerModeEnabled");
    if (!info || !class_respondsToSelector(object_getClass(info), asks)) return Known::unknown;
    return reinterpret_cast<BOOL (*)(id, SEL)>(objc_msgSend)(info, asks) ? Known::yes : Known::no;
}

Stands stands() {
    switch (IOPSGetBatteryWarningLevel()) {
        case kIOPSLowBatteryWarningNone:  return Stands::enough;
        case kIOPSLowBatteryWarningEarly: return Stands::low;
        case kIOPSLowBatteryWarningFinal: return Stands::critical;
    }
    return Stands::unknown;
}

Cell cell_of(CFDictionaryRef source) {
    const auto type = words(source, kIOPSTypeKey), name = words(source, kIOPSNameKey);
    const bool own  = type == kIOPSInternalBatteryType;
    Cell cell{.device = {.kind = Kind::Power, .id = name, .name = own ? "the battery" : name, .vendor = own ? "apple" : ""}};
    if (own) cell.device.traits.emplace("builtin", "1");
    auto& is = cell.is;
    is.feeds = own || type == kIOPSUPSType;
    const auto holds = number(source, kIOPSCurrentCapacityKey), most = number(source, kIOPSMaxCapacityKey);
    if (holds && most && *most > 0) is.charge = static_cast<std::uint32_t>(std::clamp(static_cast<int>(std::lround(100.0 * *holds / *most)), 0, 100));
    if (number(source, kIOPSIsChargingKey) == 1) is.does = Does::charged;
    else if (words(source, kIOPSPowerSourceStateKey) == kIOPSBatteryPowerValue) is.does = Does::used;
    else if (words(source, kIOPSPowerSourceStateKey) == kIOPSACPowerValue) is.does = Does::kept;
    // Minutes, and -1 while it is being reckoned.
    if (const auto left = is.does == Does::used ? number(source, kIOPSTimeToEmptyKey) : is.does == Does::charged ? number(source, kIOPSTimeToFullChargeKey) : std::nullopt; left && *left > 0)
        is.left = static_cast<std::uint32_t>(*left) * 60;
    if (is.feeds) is.stands = stands();
    return cell;
}

// One thread of this program's whose loop the system calls.
class Loop {
public:
    explicit Loop(std::function<void()> woken) : woken_{std::move(woken)} {
        std::ignore = saves();    // it is said to those who have asked
        std::promise<void> runs;
        // Signalled, it is done as soon as the loop runs: the loop's own end would be lost where it does not run yet.
        CFRunLoopSourceContext ending{};
        ending.perform = [](void*) { CFRunLoopStop(CFRunLoopGetCurrent()); };
        ends_.reset(CFRunLoopSourceCreate(nullptr, 0, &ending));
        thread_ = std::jthread{[this, &runs] {
            loop_ = CFRunLoopGetCurrent();
            CFRunLoopAddSource(loop_, ends_.get(), kCFRunLoopDefaultMode);
            const auto called = [](void* self) { static_cast<Loop*>(self)->woken_(); };
            const Own<CFRunLoopSourceRef> source{IOPSNotificationCreateRunLoopSource(called, this)};
            if (source) CFRunLoopAddSource(loop_, source.get(), kCFRunLoopDefaultMode);
            const auto mode = [](CFNotificationCenterRef, void* self, CFNotificationName, const void*, CFDictionaryRef) { static_cast<Loop*>(self)->woken_(); };
            CFNotificationCenterAddObserver(CFNotificationCenterGetLocalCenter(), this, mode, CFSTR("NSProcessInfoPowerStateDidChangeNotification"), nullptr, CFNotificationSuspensionBehaviorDeliverImmediately);
            runs.set_value();
            CFRunLoopRun();
            CFNotificationCenterRemoveEveryObserver(CFNotificationCenterGetLocalCenter(), this);
        }};
        runs.get_future().wait();
    }
    ~Loop() {
        CFRunLoopSourceSignal(ends_.get());
        CFRunLoopWakeUp(loop_);
    }
    Loop(const Loop&) = delete;
    Loop& operator=(const Loop&) = delete;

private:
    std::function<void()>   woken_;
    Own<CFRunLoopSourceRef> ends_;
    CFRunLoopRef            loop_ { nullptr };
    std::jthread            thread_;    // last: it is gone before what it uses
};

class Sources final : public Backend {
public:
    Now now() override {
        Now now{.supply = {.saves = saves()}};
        const Own<CFTypeRef> all{IOPSCopyPowerSourcesInfo()};
        if (!all) return now;
        const Own<CFArrayRef> list{IOPSCopyPowerSourcesList(all.get())};
        for (CFIndex i = 0; list && i < CFArrayGetCount(list.get()); ++i) {
            const auto source = IOPSGetPowerSourceDescription(all.get(), CFArrayGetValueAtIndex(list.get(), i));
            if (source && number(source, kIOPSIsPresentKey).value_or(1) != 0 && !words(source, kIOPSNameKey).empty()) now.cells.push_back(cell_of(source));
        }
        // A string that is not this program's to let go.
        if (const auto by = IOPSGetProvidingPowerSourceType(all.get())) now.supply.outside = CFEqual(by, CFSTR(kIOPSACPowerValue)) ? Known::yes : Known::no;
        return now;
    }
    std::shared_ptr<void> tells(std::function<void()> woken) override { return std::make_shared<Loop>(std::move(woken)); }
};

}  // namespace

std::unique_ptr<Backend> by_system() { return std::make_unique<Sources>(); }

}  // namespace openhal::power
