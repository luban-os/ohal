// The input devices of a Linux system: what each is, and its events in the words of openhal.
module;
#ifdef __linux__
#include <cerrno>
#include <fcntl.h>
#include <linux/input.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

module openhal.display.evdev;

import std;
import openhal.link.talk;

#ifdef __linux__

namespace openhal::display {

using input::Event;
namespace ev = input::ev;

namespace {

constexpr std::string_view kDirectory = "/dev/input/";

template <std::size_t Bits>
struct Set_of_bits {
    std::array<unsigned long, (Bits + 8 * sizeof(long) - 1) / (8 * sizeof(long))> words{};
    bool has(std::size_t i) const { return i < Bits && (words[i / (8 * sizeof(long))] >> i % (8 * sizeof(long)) & 1); }
};
template <std::size_t Bits>
Set_of_bits<Bits> bits(int fd, unsigned type) {
    Set_of_bits<Bits> out;
    ::ioctl(fd, EVIOCGBIT(type, sizeof out.words), out.words.data());
    return out;
}

std::string text_of(int fd, unsigned long request) {
    std::array<char, 256> text{};
    return ::ioctl(fd, request, text.data()) > 0 ? std::string(text.data()) : std::string{};
}

Descriptor open_at(const std::string& path) {
    Descriptor fd{::open(path.c_str(), O_RDWR | O_CLOEXEC | O_NONBLOCK)};
    return fd ? std::move(fd) : Descriptor{::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK)};    // its lamps are another's
}
void reads_alone(int fd) {
    int clock = 1;    // CLOCK_MONOTONIC, by which openhal tells times
    ::ioctl(fd, EVIOCSCLOCKID, &clock);
    ::ioctl(fd, EVIOCGRAB, 1);    // and no console reads along
}

}  // namespace

Hands::Hands(std::function<std::uint32_t()> next) : next_{std::move(next)}, watch_{::inotify_init1(IN_CLOEXEC | IN_NONBLOCK)} {
    // Watched before it is looked at: what comes between the two is seen twice, and not missed.
    if (watch_) ::inotify_add_watch(watch_.get(), "/dev/input", IN_CREATE | IN_ATTRIB | IN_DELETE);
    look();
}

bool Hands::any_gamepad() const { return std::ranges::any_of(devices_, [](const Device& d) { return d.can.kinds == input::kind::gamepad; }); }

void Hands::begin(Talk& talk, std::function<std::uint32_t()> upon) {
    talk_ = &talk, upon_ = std::move(upon);
    for (auto& d : devices_) say(d);
}

void Hands::descriptors(std::vector<int>& out) const {
    if (watch_) out.push_back(watch_.get());
    for (const auto& d : devices_)
        if (d.fd) out.push_back(d.fd.get());
}

void Hands::look() {
    std::error_code ignored;
    // One that is not open does not say that it went.
    std::erase_if(devices_, [&](const Device& d) {
        const bool gone = !d.fd && !std::filesystem::exists(d.path, ignored);
        if (gone && talk_) talk_->say(provider::Gone{d.number, "it was taken away"});
        return gone;
    });
    for (const auto& entry : std::filesystem::directory_iterator(kDirectory, ignored)) {
        const auto path = entry.path().string();
        if (!entry.path().filename().string().starts_with("event") || std::ranges::contains(devices_, path, &Device::path)) continue;
        if (auto device = opened(path)) {
            devices_.push_back(*std::move(device));
            if (talk_) say(devices_.back());
        }
    }
}

std::optional<Hands::Device> Hands::opened(const std::string& path) {
    Descriptor fd = open_at(path);
    if (!fd) return std::nullopt;
    const int  f     = fd.get();
    const auto types = bits<EV_CNT>(f, 0);
    const auto keys  = bits<KEY_CNT>(f, EV_KEY);
    const auto rel   = bits<REL_CNT>(f, EV_REL);
    const auto abs   = bits<ABS_CNT>(f, EV_ABS);
    Set_of_bits<INPUT_PROP_CNT> properties;
    ::ioctl(f, EVIOCGPROP(sizeof properties.words), properties.words.data());

    Device d{.path = path};
    const bool fingers = abs.has(ABS_MT_POSITION_X) && abs.has(ABS_MT_POSITION_Y), direct = properties.has(INPUT_PROP_DIRECT);
    if (keys.has(BTN_GAMEPAD) && abs.has(ABS_X)) d.can.kinds = input::kind::gamepad;
    else if (keys.has(BTN_TOOL_PEN) && abs.has(ABS_X)) d.can.kinds = input::kind::pen;
    else if (fingers && direct) d.can.kinds = input::kind::touch;
    else {
        if (keys.has(KEY_ENTER) && keys.has(KEY_A)) d.can.kinds |= input::kind::keyboard;
        if ((rel.has(REL_X) && rel.has(REL_Y)) || (abs.has(ABS_X) && (keys.has(BTN_LEFT) || keys.has(BTN_TOUCH)))) d.can.kinds |= input::kind::pointer;
    }
    // The keys beside a keyboard, those of a case: they are typed as well.
    if (d.can.kinds == 0 && types.has(EV_KEY)) d.can.kinds = input::kind::keyboard;
    if (d.can.kinds == 0) return std::nullopt;
    if (fingers && !direct && keys.has(BTN_TOOL_FINGER)) d.pad.emplace(), d.can.kinds = input::kind::pointer;
    d.fine_wheel = rel.has(ev::rel_wheel_hi);

    for (std::uint16_t code = 0; code < ABS_CNT; ++code) {
        input_absinfo is{};
        if (!abs.has(code) || ::ioctl(f, EVIOCGABS(code), &is) != 0) continue;
        const bool place = code == ABS_X || code == ABS_Y || code == ABS_MT_POSITION_X || code == ABS_MT_POSITION_Y;
        if (d.pad) {
            if (place) d.ranges[code] = {is.minimum, is.maximum};
            continue;
        }
        const bool across = place && d.can.kinds != input::kind::gamepad;
        if (across) d.ranges[code] = {is.minimum, is.maximum};
        d.can.axes.append_range(std::array<std::uint32_t, 3>{code, across ? 0u : static_cast<std::uint32_t>(is.minimum), across ? static_cast<std::uint32_t>(input::kAxisMost) : static_cast<std::uint32_t>(is.maximum)});
    }
    d.bound = !d.ranges.empty() && !d.pad;

    input_id id{};
    ::ioctl(f, EVIOCGID, &id);
    auto where = text_of(f, EVIOCGUNIQ(255));
    if (where.empty()) where = text_of(f, EVIOCGPHYS(255));
    if (where.empty()) where = path;
    const auto name = text_of(f, EVIOCGNAME(255));
    d.known = {.kind = openhal::Kind::Input, .id = std::format("{:04x}-{:04x}-{:04x}-{}", id.bustype, id.vendor, id.product, where), .name = name.empty() ? "an input device" : name};
    // Two parts of one thing may say the same of themselves.
    if (std::ranges::contains(devices_, d.known.id, [](const Device& o) { return o.known.id; })) d.known.id += "-" + path.substr(kDirectory.size());

    if (d.can.kinds != input::kind::gamepad || gamepads_) reads_alone(f), d.fd = std::move(fd);
    d.number = next_();
    d.can.device = d.number;
    return d;
}

void Hands::listens(std::uint32_t kinds) {
    if (gamepads_ == ((kinds & input::kind::gamepad) != 0)) return;
    gamepads_ = !gamepads_;
    for (auto& d : devices_)
        if (d.can.kinds == input::kind::gamepad) gamepads_ ? opens(d) : void(d.fd = Descriptor{});
}

// How its axes stand is said with it.
void Hands::opens(Device& d) {
    d.fd = open_at(d.path), d.shaking = -1, d.gathered.clear();
    if (!d.fd) return;
    reads_alone(d.fd.get());
    std::vector<Event> stand;
    for (std::size_t i = 0; i < d.can.axes.size(); i += 3)
        if (input_absinfo is{}; ::ioctl(d.fd.get(), EVIOCGABS(d.can.axes[i]), &is) == 0) stand.push_back({ev::abs, static_cast<std::uint16_t>(d.can.axes[i]), is.value});
    talk_->report(d.number, link::now(), stand);
}

void Hands::say(Device& d) {
    d.can.display = d.bound && upon_ ? upon_() : 0;
    talk_->there(d.number, d.known, d.can);
}

void Hands::read(int descriptor) {
    if (descriptor == watch_.get()) {
        std::array<char, 4096> named;
        while (::read(descriptor, named.data(), named.size()) > 0) {}
        return look();
    }
    const auto at = std::ranges::find(devices_, descriptor, [](const Device& d) { return d.fd.get(); });
    if (at == devices_.end()) return;
    read(*at);
    if (at->lost) {
        talk_->let_go(at->number, link::now());
        talk_->say(provider::Gone{at->number, "it was taken away"});
        devices_.erase(at);
    }
}

void Hands::read(Device& d) {
    std::array<input_event, 64> events;
    for (;;) {
        const auto n = ::read(d.fd.get(), events.data(), sizeof events);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return void(d.lost = n == 0 || errno != EAGAIN);
        for (const auto& e : std::span(events).first(static_cast<std::size_t>(n) / sizeof(input_event))) take(d, e);
    }
}

void Hands::take(Device& d, const input_event& e) {
    if (e.type == EV_SYN) {
        if (e.code == SYN_REPORT) whole(d, static_cast<std::uint64_t>(e.input_event_sec) * 1'000'000'000 + static_cast<std::uint64_t>(e.input_event_usec) * 1000);
        // More happened than was read: what is held is not known any more, and what is not is let go.
        if (e.code == SYN_DROPPED) d.gathered.clear(), talk_->let_go(d.number, link::now());
        return;
    }
    if (d.pad && e.type == EV_ABS) {
        auto& p = *d.pad;
        if (e.code == ABS_MT_SLOT) p.slot = static_cast<std::size_t>(std::clamp(e.value, 0, static_cast<int>(p.now.size())));
        if (p.slot >= p.now.size()) return;
        auto& finger = p.now[p.slot];
        if (e.code == ABS_MT_TRACKING_ID) e.value < 0 ? finger.reset() : void(finger.emplace(-1, -1)), p.before[p.slot].reset();
        if (finger && e.code == ABS_MT_POSITION_X) finger->first = e.value;
        if (finger && e.code == ABS_MT_POSITION_Y) finger->second = e.value;
        return;
    }
    if (e.type == EV_KEY) {
        // Which tool is upon a pad is not told: it is a pointer.
        if (d.pad && (e.code < BTN_MOUSE || e.code >= BTN_JOYSTICK)) return;
        // A tablet of a machine and a touch screen of one finger press what a pointer does.
        const auto code = d.can.kinds == input::kind::pointer && e.code == BTN_TOUCH ? static_cast<std::uint16_t>(BTN_LEFT) : e.code;
        d.gathered.push_back({ev::key, code, e.value});
    } else if (e.type == EV_REL) {
        if (e.code == REL_WHEEL || e.code == REL_HWHEEL) {
            if (!d.fine_wheel) d.gathered.push_back({ev::rel, e.code == REL_WHEEL ? ev::rel_wheel_hi : ev::rel_hwheel_hi, e.value * 120});
        } else d.gathered.push_back({ev::rel, e.code, e.value});
    } else if (e.type == EV_ABS) {
        auto value = e.value;
        if (const auto range = d.ranges.find(e.code); range != d.ranges.end()) {
            const auto [least, most] = range->second;
            value = most > least ? static_cast<std::int32_t>(std::clamp((std::int64_t{value} - least) * input::kAxisMost / (std::int64_t{most} - least), std::int64_t{0}, std::int64_t{input::kAxisMost})) : 0;
        }
        d.gathered.push_back({ev::abs, e.code, value});
    }
}

// One finger moves the pointer, two turn the wheels.
void Hands::pad_moved(Device& d) {
    auto&  p = *d.pad;
    double x = 0, y = 0;
    int    count = 0, moved = 0;
    for (std::size_t i = 0; i < p.now.size(); ++i) {
        if (!p.now[i] || p.now[i]->first < 0 || p.now[i]->second < 0) continue;
        ++count;
        if (p.before[i]) ++moved, x += p.now[i]->first - p.before[i]->first, y += p.now[i]->second - p.before[i]->second;
        p.before[i] = p.now[i];
    }
    if (moved == 0) return;
    // Across the pad is most of the way across a display.
    const auto range = d.ranges.contains(ABS_MT_POSITION_X) ? d.ranges.at(ABS_MT_POSITION_X) : Range{0, 1000};
    const auto part  = (count == 1 ? 1600. : 2400.) / std::max(range.most - range.least, 1) / moved;
    p.rest_x += x * part, p.rest_y += y * part;
    const auto whole_x = static_cast<std::int32_t>(p.rest_x), whole_y = static_cast<std::int32_t>(p.rest_y);
    p.rest_x -= whole_x, p.rest_y -= whole_y;
    if (whole_x) d.gathered.push_back({ev::rel, count == 1 ? ev::rel_x : ev::rel_hwheel_hi, count == 1 ? whole_x : -whole_x});
    if (whole_y) d.gathered.push_back({ev::rel, count == 1 ? ev::rel_y : ev::rel_wheel_hi, whole_y});
}

void Hands::whole(Device& d, std::uint64_t when) {
    if (d.pad) pad_moved(d);
    auto events = std::exchange(d.gathered, {});
    if (!talk_ || events.empty()) return;
    if (d.bound) talk_->over(d.number, upon_(), when);
    talk_->report(d.number, when, events);
}

void Hands::effect(const input::Effect& e) {
    const auto d = std::ranges::find(devices_, e.device, &Device::number);
    if (d == devices_.end() || !d->fd) return;
    const auto write = [&](std::initializer_list<input_event> events) { [[maybe_unused]] const auto n = ::write(d->fd.get(), events.begin(), events.size() * sizeof(input_event)); };
    const auto one   = [](unsigned type, unsigned code, int value) { return input_event{.type = static_cast<unsigned short>(type), .code = static_cast<unsigned short>(code), .value = value}; };
    if (d->can.kinds & input::kind::keyboard)
        write({one(EV_LED, LED_NUML, (e.lamps & 1) != 0), one(EV_LED, LED_CAPSL, (e.lamps & 2) != 0), one(EV_LED, LED_SCROLLL, (e.lamps & 4) != 0), one(EV_SYN, SYN_REPORT, 0)});
    if (d->can.kinds & input::kind::gamepad) {
        ff_effect shakes{};
        shakes.type = FF_RUMBLE, shakes.id = d->shaking;
        shakes.replay.length = static_cast<unsigned short>(std::min(e.milliseconds, 65535u));
        shakes.u.rumble.strong_magnitude = static_cast<unsigned short>(std::min(e.strong, 65535u));
        shakes.u.rumble.weak_magnitude   = static_cast<unsigned short>(std::min(e.weak, 65535u));
        if (::ioctl(d->fd.get(), EVIOCSFF, &shakes) != 0) return;
        d->shaking = shakes.id;
        write({one(EV_FF, static_cast<unsigned>(shakes.id), e.strong || e.weak ? 1 : 0)});
    }
}

}  // namespace openhal::display

#endif
