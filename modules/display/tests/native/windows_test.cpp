// Displays that are windows, against openhal's check, on a system of SDL's that shows them to nobody, so that these cases run
// where no person sits. OPENHAL_TEST_WINDOWS=1 takes the system's own, before the person who is there, and `nobody` where there is none.
//
// The windows are of the case's own thread, as some systems want it; the user is on another.
#define SDL_MAIN_HANDLED 1
#include <SDL3/SDL.h>
import std;
import mcpplibs.mtest;
import openhal.client.displays;
import openhal.conformance;
import openhal.conformance.display;
import openhal.display.system;
import openhal.input;
import openhal.provider;
import openkal.fs;
import openkal.types;

using namespace mcpplibs::mtest;
using namespace openhal;
using namespace openhal::display;
using namespace std::chrono_literals;

namespace {

bool said(std::string_view what) {
    static const std::string is = [] { const auto* v = std::getenv("OPENHAL_TEST_WINDOWS"); return std::string(v ? v : ""); }();
    return is == what;
}
bool the_systems() { return said("1") || said("nobody"); }

// Runs on the windows' thread, and is waited for.
void there(const std::function<void()>& act) {
    SDL_RunOnMainThread([](void* of) { (*static_cast<const std::function<void()>*>(of))(); }, const_cast<std::function<void()>*>(&act), true);
}
SDL_Window* window_of(std::uint32_t display) {
    int               count = 0;
    SDL_Window** const all  = SDL_GetWindows(&count);
    SDL_Window*        found = nullptr;
    for (int i = 0; i < count; ++i)
        if (SDL_GetNumberProperty(SDL_GetWindowProperties(all[i]), "openhal.display", 0) == display) found = all[i];
    SDL_free(all);
    return found;
}

// openhal's harness; what a person does is given to SDL as its system would give it.
struct Checked {
    std::shared_ptr<client::Displays>          user;
    std::vector<std::shared_ptr<link::Shared>> made;
    bool                                       first { true };

    std::span<std::byte> memory(std::uint64_t bytes) {
        auto shared = link::Shared::make(bytes);
        return shared ? made.emplace_back(*std::move(shared))->bytes() : std::span<std::byte>{};
    }
    void send(const display::Message& m) { user->say(m, handles_of(m) ? std::span(&made.back()->file(), 1) : std::span<const link::Held>{}); }
    std::optional<display::Message> receive() {
        if (std::exchange(first, false)) return user->hello();
        return user->wait(10s);
    }
    std::optional<conformance::Sight> sees(std::uint32_t display) {
        if (the_systems()) return std::nullopt;
        std::optional<conformance::Sight> out;
        there([&] {
            auto* const window   = window_of(display);
            auto* const renderer = window ? SDL_GetRenderer(window) : nullptr;
            auto* const read     = renderer ? SDL_RenderReadPixels(renderer, nullptr) : nullptr;
            // Without a renderer the picture is in the window's own memory.
            auto* const from     = read || !window ? read : SDL_GetWindowSurface(window);
            auto* const surface  = from ? SDL_ConvertSurface(from, SDL_PIXELFORMAT_ARGB8888) : nullptr;
            if (surface) {
                out.emplace(static_cast<std::uint32_t>(surface->w), static_cast<std::uint32_t>(surface->h));
                for (int y = 0; y < surface->h; ++y) {
                    const auto* const row = reinterpret_cast<const std::uint32_t*>(static_cast<const std::byte*>(surface->pixels) + static_cast<std::ptrdiff_t>(y) * surface->pitch);
                    out->pixels.insert(out->pixels.end(), row, row + surface->w);
                }
            }
            SDL_DestroySurface(surface), SDL_DestroySurface(read);
        });
        return out;
    }
    template <class F>
    static bool happens(std::uint32_t display, F with) {
        there([&] {
            auto* const window = window_of(display);
            if (!window) return;
            SDL_Event e{};
            with(e, window, SDL_GetWindowID(window));
            if (e.type != 0) SDL_PushEvent(&e);
        });
        return true;
    }
    bool types(std::uint32_t display, const std::vector<input::Event>& events) {
        for (const auto& one : events)
            happens(display, [&](SDL_Event& e, SDL_Window*, SDL_WindowID id) {
                e.key.type = one.value ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP, e.key.windowID = id, e.key.down = one.value != 0;
                e.key.scancode = one.code == 30 ? SDL_SCANCODE_A : SDL_SCANCODE_UNKNOWN;
            });
        return true;
    }
    bool points(std::uint32_t display, std::uint32_t x, std::uint32_t y) {
        return happens(display, [&](SDL_Event& e, SDL_Window* window, SDL_WindowID id) {
            int width = 0, height = 0;
            SDL_GetWindowSize(window, &width, &height);
            e.motion.type = SDL_EVENT_MOUSE_MOTION, e.motion.windowID = id;
            e.motion.x = float(x) * float(width) / 32768.f, e.motion.y = float(y) * float(height) / 32768.f;
        });
    }
    bool resizes(std::uint32_t display, std::uint32_t width, std::uint32_t height) {
        // Said in its pixels, and a system may have several of them in one of its units.
        return happens(display, [&](SDL_Event&, SDL_Window* window, SDL_WindowID) {
            const auto density = SDL_GetWindowPixelDensity(window);
            SDL_SetWindowSize(window, static_cast<int>(std::lround(static_cast<float>(width) / density)), static_cast<int>(std::lround(static_cast<float>(height) / density)));
        });
    }
    bool closes(std::uint32_t display) {
        return happens(display, [&](SDL_Event& e, SDL_Window*, SDL_WindowID id) { e.window.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED, e.window.windowID = id; });
    }
};
static_assert(conformance::DisplayHarness<Checked>);

// `does` with a user at windows; the windows go when it is done.
void with_windows(const std::function<void(Checked&)>& does) {
    if (!the_systems()) {
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
        SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software");
    }
    auto had = windows();
    if (!had && the_systems()) skip(had.error());
    expect(fatal(had.has_value())) << (had ? "" : had.error());
    auto ends = link::End::pair();
    expect(fatal(ends.has_value()));
    std::atomic<bool> done{false};
    std::jthread user{[&, end = ends->first] {
        if (auto met = client::Displays::at({end, nullptr})) {
            Checked checked{*std::move(met)};
            does(checked);
        }
        done = true;
    }};
    ends->first.reset();
    display::serve(std::move(ends->second), **had);
    // What is still asked of the windows' thread is answered, where the provider has ended it.
    while (!done) SDL_PumpEvents(), std::this_thread::sleep_for(1ms);
}

template <class M>
std::optional<M> until(Checked& c, auto is) {
    while (auto said = c.receive())
        if (auto* m = std::get_if<M>(&*said); m && is(*m)) return std::move(*m);
    return std::nullopt;
}
constexpr std::uint32_t kOne = kAskedFor + 1;

// Wayland gives the clipboard to a program that somebody has pressed a button for, once for each press. Whoever is there (tools/ci/person.py)
// presses upon a display that is shown.
struct Pressed {
    Checked&      by;
    std::uint32_t display, width, height;
    std::uint64_t number { 0 };

    static bool here() {
        bool wayland = false;
        there([&] { const char* const v = SDL_GetCurrentVideoDriver(); wayland = v && std::string_view(v) == "wayland"; });
        return wayland;
    }
    // Waits for a press from now on; on other systems nobody has to.
    bool again() {
        if (!here()) return true;
        if (number == 0) {
            const auto unit = link::Shared::unit(), bytes = (std::uint64_t{width} * height * 4 + unit - 1) / unit * unit;
            std::ranges::fill(by.memory(bytes), std::byte{0xff});
            by.send(provider::Memory{1, bytes});
        }
        // What was pressed before a frame is told before it is shown.
        by.send(Frame{.display = display, .number = ++number, .memory = 1, .stride = width * 4, .width = width, .height = height});
        return until<Shown>(by, [&](const Shown& s) { return s.number == number; }) && is_told();
    }
    // … and with the picture it has.
    bool is_told() {
        return !here() || until<input::Report>(by, [](const input::Report& r) {
            return std::ranges::contains(r.events | std::views::transform(input::Event::of), input::Event{input::ev::key, input::ev::middle, 1});
        });
    }
};

}  // namespace

UTest Windows__HoldWhatOpenhalAsks{"Windows.HoldWhatOpenhalAsks", tag{"display"}, clause{"HAL-DISPLAY-WINDOWS"}, [] {
    conformance::Report every, own;
    with_windows([&](Checked& c) { every = conformance::check_provider<display::Message>(c, display::kInterface); });
    with_windows([&](Checked& c) { own = conformance::check_display(c); });
    for (const auto& r : {every, own})
        for (const auto& line : r.failed) expect(false) << line;
    expect(own.held >= 18) << own.held;
}};

UTest Windows__WhatAPersonDoesIsTold{"Windows.WhatAPersonDoesIsTold", tag{"display"}, clause{"HAL-DISPLAY-WINDOWS"}, [] {
    using input::Event, input::Report;
    namespace ev = input::ev;
    std::vector<std::string> wrong;
    with_windows([&](Checked& c) {
        const auto held = [&](bool b, std::string_view what) { if (!b) wrong.emplace_back(what); };
        const auto reported = [&](std::vector<Event> what) {
            return until<Report>(c, [&](const Report& r) { return std::ranges::equal(r.events | std::views::transform(Event::of), what); }).has_value();
        };
        c.send(Open{.display = kOne, .title = "one", .width = 200, .height = 100});
        until<Display>(c, [](const Display&) { return true; });
        // A pointer comes to a display before anything is said of where it is upon it.
        c.points(kOne, 0, 0);
        held(until<input::Capabilities>(c, [](const input::Capabilities& k) { return k.kinds == input::kind::pointer && k.display == kOne; }).has_value(), "the pointer comes over the display");
        held(reported({{ev::key, ev::here, 1}}), "and says so");
        Checked::happens(kOne, [](SDL_Event& e, SDL_Window*, SDL_WindowID id) { e.button.type = SDL_EVENT_MOUSE_BUTTON_DOWN, e.button.windowID = id, e.button.button = SDL_BUTTON_RIGHT, e.button.down = true; });
        held(reported({{ev::abs, ev::abs_x, 0}, {ev::abs, ev::abs_y, 0}, {ev::key, ev::right, 1}}), "a button, and where");
        Checked::happens(kOne, [](SDL_Event& e, SDL_Window*, SDL_WindowID id) { e.wheel.type = SDL_EVENT_MOUSE_WHEEL, e.wheel.windowID = id, e.wheel.y = -0.5f; });
        held(reported({{ev::rel, ev::rel_wheel_hi, -60}}), "half a notch of a wheel");
        // Held, a pointer goes on being told of by the window that holds it, also outside it (openhal §6.11).
        const auto moved = [](float across, float down, SDL_MouseButtonFlags buttons) {
            Checked::happens(kOne, [=](SDL_Event& e, SDL_Window* window, SDL_WindowID id) {
                int width = 0, height = 0;
                SDL_GetWindowSize(window, &width, &height);
                e.motion.type = SDL_EVENT_MOUSE_MOTION, e.motion.windowID = id, e.motion.state = buttons;
                e.motion.x = across * float(width - 1), e.motion.y = down * float(height - 1);
            });
        };
        moved(-1, 0, SDL_BUTTON_LMASK);
        held(reported({{ev::abs, ev::abs_x, -32767}, {ev::abs, ev::abs_y, 0}}), "held, it is left of the window");
        moved(2, 1, SDL_BUTTON_LMASK);
        held(reported({{ev::abs, ev::abs_x, 65534}, {ev::abs, ev::abs_y, 32767}}), "and right of it");
        moved(-1, 2, 0);
        held(reported({{ev::abs, ev::abs_x, 0}, {ev::abs, ev::abs_y, 32767}}), "not held, a place is within");
        // Text, where it is wanted: composed, and then typed; places in it are bytes.
        c.send(Typing{.display = kOne, .wanted = true, .width = 10, .height = 20});
        there([] {});
        Checked::happens(kOne, [](SDL_Event& e, SDL_Window*, SDL_WindowID id) { e.edit.type = SDL_EVENT_TEXT_EDITING, e.edit.windowID = id, e.edit.text = "zì di", e.edit.start = 2, e.edit.length = 1; });
        held(until<Text>(c, [](const Text& t) { return !t.typed && t.text == "zì di" && t.begin == 3 && t.end == 4; }).has_value(), "text that is composed");
        static const std::string long_text = [] { std::string s; for (int i = 0; i < 3000; ++i) s += "字"; return s; }();
        Checked::happens(kOne, [](SDL_Event& e, SDL_Window*, SDL_WindowID id) { e.text.type = SDL_EVENT_TEXT_INPUT, e.text.windowID = id, e.text.text = long_text.c_str(); });
        std::string typed;
        while (typed.size() < long_text.size())
            if (const auto t = until<Text>(c, [](const Text&) { return true; })) typed += t->text;
            else break;
        held(typed == long_text, "text of any length");
        // A menu over its edge goes when a person presses upon the window.
        c.send(Open{.display = kOne + 1, .width = 50, .height = 80, .framed = false, .as = As::menu, .of = kOne, .x = 180, .y = 90});
        held(until<Display>(c, [](const Display& d) { return d.display == kOne + 1; }).has_value(), "a display beside another");
        Checked::happens(kOne, [](SDL_Event& e, SDL_Window*, SDL_WindowID id) { e.button.type = SDL_EVENT_MOUSE_BUTTON_DOWN, e.button.windowID = id, e.button.button = SDL_BUTTON_LEFT, e.button.down = true; });
        held(until<provider::Gone>(c, [](const provider::Gone& g) { return g.number == kOne + 1; }).has_value(), "it goes when a person presses elsewhere");
        // Files dropped upon it.
        const auto file = std::filesystem::temp_directory_path() / std::format("openhal dropped {}", std::random_device{}());
        std::ofstream{file} << "x";
        static std::string path;
        path = file.string();
        for (const auto type : {SDL_EVENT_DROP_BEGIN, SDL_EVENT_DROP_POSITION, SDL_EVENT_DROP_FILE, SDL_EVENT_DROP_COMPLETE})
            Checked::happens(kOne, [&](SDL_Event& e, SDL_Window*, SDL_WindowID id) { e.drop.type = type, e.drop.windowID = id, e.drop.data = type == SDL_EVENT_DROP_FILE ? path.c_str() : nullptr; });
        const auto offer = until<Offer>(c, [](const Offer& o) { return o.place == Place::over && o.dropped; });
        held(offer && offer->types == std::vector<std::string>{"text/uri-list"}, "files are offered");
        if (offer) c.send(Ask{offer->number, "text/uri-list"});
        const auto files = until<Files>(c, [](const Files&) { return true; });
        held(files && files->names == std::vector{file.filename().string()} && !files->more, "and given");
        std::filesystem::remove(file);
    });
    for (const auto& line : wrong) expect(false) << line;
}};

UTest Windows__APictureNobodySeesIsNotSeen{"Windows.APictureNobodySeesIsNotSeen", tag{"display"}, clause{"HAL-DISPLAY-WINDOWS"}, [] {
    std::vector<std::string> wrong;
    with_windows([&](Checked& c) {
        const auto held = [&](bool b, std::string_view what) { if (!b) wrong.emplace_back(what); };
        c.send(Open{.display = kOne, .title = "one", .width = 64, .height = 32});
        until<Display>(c, [](const Display&) { return true; });
        const auto unit = link::Shared::unit(), bytes = (std::uint64_t{64 * 32 * 4} + unit - 1) / unit * unit;
        const auto memory = c.memory(bytes);
        const auto draws = [&](std::uint64_t number, std::uint32_t pixel, std::vector<std::uint32_t> changed = {}) {
            std::ranges::fill(std::span(reinterpret_cast<std::uint32_t*>(memory.data()), 64 * 32), pixel);
            c.send(Frame{.display = kOne, .number = number, .memory = 1, .stride = 64 * 4, .width = 64, .height = 32, .changed = std::move(changed)});
        };
        const auto stands = [&](SDL_EventType what, bool seen) {
            Checked::happens(kOne, [&](SDL_Event& e, SDL_Window* window, SDL_WindowID id) {
                seen ? SDL_ShowWindow(window) : SDL_HideWindow(window);
                e.window.type = what, e.window.windowID = id;
            });
            return until<State>(c, [&](const State& s) { return ((s.flags & is::seen) != 0) == seen; }).has_value();
        };
        c.send(provider::Memory{1, bytes});
        draws(1, 0xff102030u);
        held(until<Shown>(c, [](const Shown& s) { return s.number == 1; }).has_value(), "a picture is seen");
        held(stands(SDL_EVENT_WINDOW_HIDDEN, false), "the window is put away");
        draws(2, 0xff405060u, {0, 0, 8, 8});    // it says what changed, and the window missed it
        bool early = false;
        for (const auto by = std::chrono::steady_clock::now() + 200ms; std::chrono::steady_clock::now() < by;)
            if (const auto said = c.user->wait(50ms)) early = early || std::holds_alternative<Shown>(*said);
        held(!early, "nothing is shown to nobody");
        held(stands(SDL_EVENT_WINDOW_SHOWN, true), "the window is back");
        held(until<Shown>(c, [](const Shown& s) { return s.number == 2; }).has_value(), "and its picture is seen");
        if (the_systems()) return;    // whose windows nobody can look at
        const auto sight = c.sees(kOne);
        held(sight && !sight->pixels.empty() && std::ranges::all_of(sight->pixels, [](std::uint32_t p) { return (p & 0xffffffu) == 0x405060u; }), "all of it");
    });
    for (const auto& line : wrong) expect(false) << line;
}};

// What a graphics card held can be lost at any moment: the picture is laid out anew, and who waits for its answer has it.
UTest Windows__APictureLaidOutAnewKeepsItsAnswer{"Windows.APictureLaidOutAnewKeepsItsAnswer", tag{"display"}, clause{"HAL-DISPLAY-WINDOWS"}, [] {
    std::vector<std::string> wrong;
    with_windows([&](Checked& c) {
        c.send(Open{.display = kOne, .title = "one", .width = 64, .height = 32});
        until<Display>(c, [](const Display&) { return true; });
        const auto unit = link::Shared::unit(), bytes = (std::uint64_t{64 * 32 * 4} + unit - 1) / unit * unit;
        std::ranges::fill(c.memory(bytes), std::byte{0x40});
        c.send(provider::Memory{1, bytes});
        for (std::uint64_t number = 1; number <= 20; ++number) {
            c.send(Frame{.display = kOne, .number = number, .memory = 1, .stride = 64 * 4, .width = 64, .height = 32});
            std::this_thread::sleep_for(2ms);    // it is drawn, and will be said to be seen at the next refresh
            Checked::happens(kOne, [](SDL_Event& e, SDL_Window*, SDL_WindowID) { e.type = SDL_EVENT_RENDER_TARGETS_RESET; });
            std::optional<std::uint64_t> seen;
            for (const auto by = std::chrono::steady_clock::now() + 1s; !seen && std::chrono::steady_clock::now() < by;)
                if (const auto said = c.user->wait(50ms))
                    if (const auto* s = std::get_if<Shown>(&*said)) seen = s->number;
            if (seen != number) return void(wrong.push_back(std::format("picture {} has the answer {}", number, seen ? std::to_string(*seen) : "of none")));
        }
    });
    for (const auto& line : wrong) expect(false) << line;
}};

UTest Windows__APictureMayBeLargerThanItsWindow{"Windows.APictureMayBeLargerThanItsWindow", tag{"display"}, clause{"HAL-DISPLAY-WINDOWS"}, [] {
    std::vector<std::string> wrong;
    with_windows([&](Checked& c) {
        const auto held = [&](bool b, std::string_view what) { if (!b) wrong.emplace_back(what); };
        c.send(Open{.display = kOne, .title = "one", .width = 400, .height = 200});
        until<Display>(c, [](const Display&) { return true; });
        const auto unit = link::Shared::unit(), bytes = (std::uint64_t{400 * 200 * 4} + unit - 1) / unit * unit;
        const auto memory = c.memory(bytes);
        std::ranges::fill(std::span(reinterpret_cast<std::uint32_t*>(memory.data()), 400 * 200), 0xff102030u);
        const auto draws = [&](std::uint64_t number, std::vector<std::uint32_t> changed = {}) {
            c.send(Frame{.display = kOne, .number = number, .memory = 1, .stride = 400 * 4, .width = 400, .height = 200, .changed = std::move(changed)});
            return until<Shown>(c, [&](const Shown& s) { return s.number == number; }).has_value();
        };
        c.send(provider::Memory{1, bytes});
        held(draws(1), "a picture is seen");
        c.resizes(kOne, 200, 100);
        held(until<Display>(c, [](const Display& d) { return Mode::of(d.mode).width <= 200; }).has_value(), "the window is smaller");
        // The program has not drawn for the new size yet. What is asked beyond a window ends a program of X11.
        held(draws(2, {300, 150, 40, 20}), "a change beside the window");
        held(draws(3, {180, 90, 40, 20}), "a change over the window's edge");
    });
    for (const auto& line : wrong) expect(false) << line;
}};

// What a window of an X server shows, by a connection of one's own; nothing on other systems.
std::optional<std::vector<std::uint32_t>> looks_at(std::uint32_t display, std::uint32_t width, std::uint32_t height) {
    Sint64 window = 0;
    there([&] { window = SDL_GetNumberProperty(SDL_GetWindowProperties(window_of(display)), SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0); });
    if (!window) return std::nullopt;
    static SDL_SharedObject* const library = SDL_LoadObject("libX11.so.6");
    const auto find = []<class F>(F*& function, const char* name) { function = reinterpret_cast<F*>(SDL_LoadFunction(library, name)); return function != nullptr; };
    struct Image { int width, height, offset, format; const std::byte* data; int order, unit, bits, pad, depth, stride; };
    void* (*open)(const char*); int (*close)(void*); int (*release)(void*);
    Image* (*image)(void*, unsigned long, int, int, unsigned, unsigned, unsigned long, int);
    if (!library || !find(open, "XOpenDisplay") || !find(close, "XCloseDisplay") || !find(image, "XGetImage") || !find(release, "XFree")) return std::nullopt;
    std::vector<std::uint32_t> out(std::size_t{width} * height);
    void* const server = open(nullptr);
    if (!server) return std::vector<std::uint32_t>{};    // it is there no more
    auto* const seen = image(server, static_cast<unsigned long>(window), 0, 0, width, height, ~0ul, 2);
    for (std::uint32_t y = 0; seen && y < height; ++y)
        for (std::uint32_t x = 0; x < width; ++x) std::memcpy(&out[std::size_t{y} * width + x], seen->data + std::size_t{y} * static_cast<std::size_t>(seen->stride) + x * 4, 4), out[std::size_t{y} * width + x] &= 0xffffff;
    close(server);
    return out;
}

// What a window of a Mac shows, as the system composes it: one's own may be looked at. Nothing on other systems. The colours are the monitor's own,
// so black and white alone are the same numbers as were drawn. `width`, `height`: of what is beneath the border, in pixels.
std::optional<std::vector<std::uint32_t>> looks_on_a_mac(std::uint32_t display, std::uint32_t width, std::uint32_t height) {
    std::optional<std::vector<std::uint32_t>> out;
    there([&] {
        auto* const window = SDL_GetPointerProperty(SDL_GetWindowProperties(window_of(display)), SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, nullptr);
        if (!window) return;
        static const std::array libraries{SDL_LoadObject("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics"), SDL_LoadObject("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation"),
                                          SDL_LoadObject("/usr/lib/libobjc.A.dylib")};
        const auto find = []<class F>(F*& function, const char* name) {
            for (auto* const each : libraries)
                if (auto* const at = each ? SDL_LoadFunction(each, name) : nullptr) return function = reinterpret_cast<F*>(at), true;
            return false;
        };
        struct Box { double x, y, width, height; };
        constexpr double kNone = std::numeric_limits<double>::infinity();
        void* (*named)(const char*); long (*number)(void*, void*); void* (*image)(Box, std::uint32_t, std::uint32_t, std::uint32_t); void (*release)(void*);
        std::size_t (*wide)(void*); std::size_t (*high)(void*); std::size_t (*stride)(void*); void* (*provider)(void*); void* (*copy)(void*); const std::byte* (*bytes)(void*);
        if (!find(named, "sel_registerName") || !find(number, "objc_msgSend") || !find(image, "CGWindowListCreateImage") || !find(wide, "CGImageGetWidth") || !find(high, "CGImageGetHeight") || !find(stride, "CGImageGetBytesPerRow")
            || !find(provider, "CGImageGetDataProvider") || !find(copy, "CGDataProviderCopyData") || !find(bytes, "CFDataGetBytePtr") || !find(release, "CFRelease")) return;
        void* const seen = image({kNone, kNone, 0, 0}, 1u << 3, static_cast<std::uint32_t>(number(window, named("windowNumber"))), 1u | 1u << 3);
        if (!seen) return;
        if (wide(seen) >= width && high(seen) >= height) {
            void* const data = copy(provider(seen));
            auto&       all  = out.emplace(std::size_t{width} * height);
            for (std::uint32_t y = 0; y < height; ++y) std::memcpy(&all[std::size_t{y} * width], bytes(data) + (high(seen) - height + y) * stride(seen), std::size_t{width} * 4);
            release(data);
        }
        release(seen);
    });
    return out;
}

// Pictures of a Mac's window are what its layer has: each part as it was drawn, the top left where it is of another size, and nothing where the user
// has the border and drew nothing.
UTest Windows__APictureIsWhatTheWindowsLayerHas{"Windows.APictureIsWhatTheWindowsLayerHas", tag{"display"}, tag{"mac"}, clause{"HAL-DISPLAY-WINDOWS"}, [] {
    if (!said("1")) skip("there is nobody before whom windows may be opened");
    std::vector<std::string> wrong;
    bool                     looked = false;
    with_windows([&](Checked& c) {
        const auto held = [&](bool b, std::string_view what) { if (!b) wrong.emplace_back(what); };
        c.send(Open{.display = kOne, .title = "one", .width = 200, .height = 120});
        auto first = until<Display>(c, [](const Display&) { return true; });
        if (!first) return held(false, "a window");
        auto       mode   = Mode::of(first->mode);
        const auto unit   = link::Shared::unit(), bytes = (std::uint64_t{1200} * 800 * 4 + unit - 1) / unit * unit;
        const auto memory = c.memory(bytes);
        const auto pixels = std::span(reinterpret_cast<std::uint32_t*>(memory.data()), std::size_t{1200} * 800);
        c.send(provider::Memory{1, bytes});
        std::mt19937  random{3};
        std::uint64_t number = 0;
        const auto    shows  = [&](std::uint32_t display, std::uint32_t width, std::uint32_t height, std::vector<std::uint32_t> changed = {}) {
            c.send(Frame{.display = display, .number = ++number, .memory = 1, .stride = width * 4, .width = width, .height = height, .changed = std::move(changed)});
            return until<Shown>(c, [&](const Shown& s) { return s.number == number; }).has_value();
        };
        const auto fills = [&](std::uint32_t width, std::uint32_t height) { std::ranges::generate(pixels.first(std::size_t{width} * height), [&] { return random() & 1 ? 0xffffffffu : 0xff000000u; }); };
        // A moment later the system has composed it.
        const auto is_seen = [&](std::uint32_t display, std::uint32_t width, std::uint32_t height, std::uint32_t of_width, std::uint32_t of_height, std::uint32_t beyond) {
            for (int n = 0; n < 40; ++n, std::this_thread::sleep_for(25ms)) {
                const auto seen = looks_on_a_mac(display, of_width, of_height);
                if (!seen) return true;
                looked    = true;
                bool same = true;
                // The system draws a line beneath the title, upon the first row, and rounds the corners at the foot.
                for (std::uint32_t y = 2; same && y + 24 < of_height; ++y)
                    for (std::uint32_t x = 0; same && x < of_width; ++x) same = (*seen)[std::size_t{y} * of_width + x] == (x < width && y < height ? pixels[std::size_t{y} * width + x] : beyond);
                if (same) return true;
            }
            return false;
        };
        fills(mode.width, mode.height);
        held(shows(kOne, mode.width, mode.height) && is_seen(kOne, mode.width, mode.height, mode.width, mode.height, 0), "the first picture");
        for (int i = 0; i < 12; ++i) {
            std::vector<std::uint32_t> changed;
            for (int n = 0; n < 3; ++n) {
                const auto x = static_cast<std::uint32_t>(random() % (mode.width - 20)), y = static_cast<std::uint32_t>(random() % (mode.height - 20)), width = 1 + static_cast<std::uint32_t>(random() % 20), height = 1 + static_cast<std::uint32_t>(random() % 20);
                for (auto row = y; row < y + height; ++row) std::ranges::generate(pixels.subspan(std::size_t{row} * mode.width + x, width), [&] { return random() & 1 ? 0xffffffffu : 0xff000000u; });
                changed.append_range(std::array{x, y, width, height});
            }
            held(shows(kOne, mode.width, mode.height, std::move(changed)) && is_seen(kOne, mode.width, mode.height, mode.width, mode.height, 0), std::format("a part of it, {}", i));
        }
        const auto less_wide = mode.width * 2 / 3, less_high = mode.height / 2;
        fills(less_wide, less_high);
        held(shows(kOne, less_wide, less_high) && is_seen(kOne, less_wide, less_high, mode.width, mode.height, 0xff000000u), "a smaller one is at the top left, and the rest is black");
        c.resizes(kOne, mode.width + 120, mode.height + 120);
        if (const auto larger = until<Display>(c, [&](const Display& d) { return Mode::of(d.mode).width > mode.width; }); larger) mode = Mode::of(larger->mode);
        else held(false, "the window is larger");
        held(is_seen(kOne, less_wide, less_high, mode.width, mode.height, 0xff000000u), "it stays there in a larger window");
        fills(mode.width, mode.height);
        held(shows(kOne, mode.width, mode.height) && is_seen(kOne, mode.width, mode.height, mode.width, mode.height, 0), "the next is as large as the window");
        // The user has the border: what it does not draw shows what is beneath.
        c.send(Open{.display = kOne + 1, .title = "two", .width = 120, .height = 80, .framed = false});
        const auto other = until<Display>(c, [](const Display& d) { return d.display == kOne + 1; });
        if (!other) return held(false, "a window without a border");
        const auto its = Mode::of(other->mode);
        std::ranges::generate(pixels.first(std::size_t{its.width} * its.height), [&, n = 0u]() mutable { return n++ / 7 % 3 == 0 ? 0u : 0xffffffffu; });
        held(shows(kOne + 1, its.width, its.height) && is_seen(kOne + 1, its.width, its.height, its.width, its.height, 0), "nothing is seen where it drew nothing");
    });
    if (wrong.empty() && !looked) skip("this is no Mac, or its windows cannot be looked at");
    for (const auto& line : wrong) expect(false) << line;
}};

UTest Windows__APictureIsSeenFromWhereItLies{"Windows.APictureIsSeenFromWhereItLies", tag{"display"}, clause{"HAL-DISPLAY-WINDOWS"}, [] {
    std::vector<std::string> wrong;
    with_windows([&](Checked& c) {
        const auto held = [&](bool b, std::string_view what) { if (!b) wrong.emplace_back(what); };
        constexpr std::uint32_t kWidth = 240, kHeight = 120;
        c.send(Open{.display = kOne, .title = "one", .width = kWidth, .height = kHeight});
        until<Display>(c, [](const Display&) { return true; });
        // Two pictures in one memory, whose rows are longer than they are, and begin where no page does.
        constexpr std::uint32_t kStride = (kWidth + 24) * 4, kFirst = 512;
        const auto unit = link::Shared::unit(), bytes = (kFirst + std::uint64_t{kStride} * kHeight * 2 + unit - 1) / unit * unit;
        const auto memory = c.memory(bytes);
        c.send(provider::Memory{1, bytes});
        std::vector<std::uint32_t> picture(std::size_t{kWidth} * kHeight);
        std::mt19937               random{7};
        const auto upto = [&](std::uint32_t most) { return static_cast<std::uint32_t>(random() % most); };
        const auto shows = [&](std::uint64_t number, std::vector<std::uint32_t> changed) {
            const auto at = kFirst + std::uint64_t{kStride} * kHeight * (number % 2);
            for (std::uint32_t y = 0; y < kHeight; ++y) std::memcpy(memory.data() + at + std::uint64_t{kStride} * y, picture.data() + std::size_t{y} * kWidth, std::size_t{kWidth} * 4);
            c.send(Frame{.display = kOne, .number = number, .memory = 1, .offset = at, .stride = kStride, .width = kWidth, .height = kHeight, .changed = std::move(changed)});
            return until<Shown>(c, [&](const Shown& s) { return s.number == number; }).has_value();
        };
        const auto is_seen = [&](std::uint32_t width, std::uint32_t height) {
            const auto seen = looks_at(kOne, width, height);
            if (!seen) return true;
            for (std::uint32_t y = 0; y < height; ++y)
                if (!std::ranges::equal(std::span(*seen).subspan(std::size_t{y} * width, width), std::span(picture).subspan(std::size_t{y} * kWidth, width))) return false;
            return true;
        };
        std::ranges::generate(picture, [&] { return random() & 0xffffffu; });
        std::uint64_t number = 1;
        held(shows(number, {}) && is_seen(kWidth, kHeight), "the first picture");
        for (int i = 0; i < 40; ++i) {
            std::vector<std::uint32_t> changed;
            for (std::uint32_t n = 1 + upto(3); n > 0; --n) {
                const auto x = upto(kWidth - 1), y = upto(kHeight - 1), width = 1 + upto(kWidth - x), height = 1 + upto(kHeight - y), pixel = static_cast<std::uint32_t>(random()) & 0xffffffu;
                for (auto row = y; row < y + height; ++row) std::ranges::fill(std::span(picture).subspan(std::size_t{row} * kWidth + x, width), pixel);
                changed.append_range(std::array{x, y, width, height});
            }
            held(shows(++number, std::move(changed)) && is_seen(kWidth, kHeight), std::format("picture {}", number));
        }
        bool copied = false;
        there([&] { copied = SDL_GetNumberProperty(SDL_GetWindowProperties(window_of(kOne)), SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0) != 0 && SDL_WindowHasSurface(window_of(kOne)); });
        held(!copied, "an X server of this machine reads it, and nobody copies it");
        // While a person sizes the window, and after.
        for (const auto& [width, height] : {std::pair{200u, 90u}, std::pair{160u, 100u}, std::pair{kWidth, kHeight}}) {
            c.resizes(kOne, width, height);
            held(until<Display>(c, [&](const Display& d) { const auto mode = Mode::of(d.mode); return mode.width == width && mode.height == height; }).has_value(), "the window is of another size");
            for (int i = 0; i < 3; ++i) {
                std::ranges::generate(picture, [&] { return random() & 0xffffffu; });
                held(shows(++number, {}) && is_seen(width, height), std::format("picture {} in a window of {} by {}", number, width, height));
            }
        }
        // A picture whose last row ends with it, at the end of its memory: a server counts that row whole, and has not so much.
        constexpr std::uint32_t kShort = 30;
        const auto              small = (std::uint64_t{kStride} * kShort + unit - 1) / unit * unit, last = small - (std::uint64_t{kStride} * (kShort - 1) + kWidth * 4);
        const auto              own = c.memory(small);
        c.send(provider::Memory{2, small});
        c.resizes(kOne, kWidth, kShort);
        held(until<Display>(c, [&](const Display& d) { return Mode::of(d.mode).height == kShort; }).has_value(), "the window is as low as the picture");
        for (int i = 0; i < 3; ++i) {
            std::ranges::generate(picture, [&] { return random() & 0xffffffu; });
            for (std::uint32_t y = 0; y < kShort; ++y) std::memcpy(own.data() + last + std::uint64_t{kStride} * y, picture.data() + std::size_t{y} * kWidth, std::size_t{kWidth} * 4);
            c.send(Frame{.display = kOne, .number = ++number, .memory = 2, .offset = last, .stride = kStride, .width = kWidth, .height = kShort});
            held(until<Shown>(c, [&](const Shown& s) { return s.number == number; }).has_value() && is_seen(kWidth, kShort), "a picture that ends where its memory does");
        }
        // A program that makes its memory shorter harms its own pictures, and nothing of a server's that reads them. Elsewhere it ends who has them mapped here.
        if (!looks_at(kOne, 1, 1) || kal_fs_truncate(kal_file{c.made.front()->file().file()}, 0) != kal_ok) return;
        c.send(Frame{.display = kOne, .number = ++number, .memory = 1, .offset = kFirst, .stride = kStride, .width = kWidth, .height = kHeight});
        held(until<Shown>(c, [&](const Shown& s) { return s.number == number; }).has_value(), "the windows are there still");
        const auto seen = looks_at(kOne, kWidth, kShort);
        held(!seen || !seen->empty(), "and the server");
    });
    for (const auto& line : wrong) expect(false) << line;
}};

// A window at rest draws nothing for being put away and had back, and a person presses upon it as before. On Wayland a border lies over it, whose hole for it
// counts from what is said of the window next (`Compositor::stays`).
UTest Windows__OneThatComesBackHearsThePointer{"Windows.OneThatComesBackHearsThePointer", tag{"display"}, clause{"HAL-DISPLAY-WINDOWS"}, [] {
    std::vector<std::string> wrong;
    with_windows([&](Checked& c) {
        const auto held = [&](bool b, std::string_view what) { if (!b) wrong.emplace_back(what); };
        c.send(Open{.display = kOne, .title = "one", .width = 200, .height = 100});
        until<Display>(c, [](const Display&) { return true; });
        Pressed person{c, kOne, 200, 100};
        held(person.again(), "a press before");
        if (!Pressed::here()) return;
        const auto stands = [&](bool away) { return until<State>(c, [&](const State& s) { return ((s.flags & is::put_away) != 0) == away; }).has_value(); };
        // A window of the same program is pressed upon, which may then bring the other before all.
        c.send(Open{.display = kOne + 1, .title = "two", .width = 400, .height = 300});
        until<Display>(c, [](const Display& d) { return d.display == kOne + 1; });
        c.send(Set{.display = kOne, .title = "one", .flags = is::put_away});
        held(stands(true), "it is put away");
        held((Pressed{c, kOne + 1, 200, 100, 1}.again()), "a press upon the other");
        c.send(Set{.display = kOne, .title = "one", .flags = is::before_others});
        held(stands(false), "it is there again");
        c.send(Shut{kOne + 1});
        held(person.is_told(), "a press after");
    });
    for (const auto& line : wrong) expect(false) << line;
}};

UTest Windows__TheClipboardIsCarriedBothWays{"Windows.TheClipboardIsCarriedBothWays", tag{"display"}, clause{"HAL-DISPLAY-WINDOWS"}, [] {
    if (said("1")) skip("a person's clipboard is left alone");
    std::string        pasted;
    std::optional<Give> given;
    bool               offered = false, pressed = false;
    std::string        came;    // what was said once another program had the clipboard, for whoever reads that it was not this
    with_windows([&](Checked& c) {
        c.send(Open{.display = kOne, .title = "one", .width = 200, .height = 100});
        until<Display>(c, [](const Display&) { return true; });
        Pressed person{c, kOne, 200, 100};
        pressed = person.again();
        if (!pressed) return;
        // What our user has is asked for when another program pastes it, each time that one does.
        c.send(Offer{.place = Place::clipboard, .number = 9, .types = {"text/plain;charset=utf-8"}});
        std::atomic<bool> done{false};
        std::jthread pastes{[&] {
            // Until then the clipboard may hold what somebody copied before.
            for (int i = 0; i < 200 && pasted != "ours"; ++i) {
                there([&] {
                    std::size_t size = 0;
                    if (void* const data = SDL_GetClipboardData("text/plain;charset=utf-8", &size)) pasted.assign(static_cast<const char*>(data), size), SDL_free(data);
                });
                std::this_thread::sleep_for(10ms);
            }
            done = true;
        }};
        while (!done) {
            const auto said = c.user->wait(50ms);
            const auto* ask = said ? std::get_if<Ask>(&*said) : nullptr;
            if (!ask) continue;
            auto shared = link::Shared::make(link::Shared::unit());
            std::ranges::copy(std::as_bytes(std::span(std::string_view("ours"))), (*shared)->bytes().begin());
            c.user->say(Give{ask->number, ask->type, true, 4}, std::span(&(*shared)->file(), 1));
        }
        pastes.join();
        // And what another program has, when our user pastes.
        pressed = person.again();
        there([] { SDL_SetClipboardText("theirs"); });
        SDL_Event other{};
        other.clipboard.type = SDL_EVENT_CLIPBOARD_UPDATE;
        SDL_PushEvent(&other);
        // The system may say it more than once, and each time it is another offer: what was asked of the one before is not there.
        for (const auto end = std::chrono::steady_clock::now() + 10s; !(given && given->there) && std::chrono::steady_clock::now() < end;) {
            const auto said = c.user->wait(50ms);
            if (const auto* const o = said ? std::get_if<Offer>(&*said) : nullptr) came += std::format("an offer of {} types; ", o->types.size());
            else if (said) came += std::format("{}; ", said->index());
            if (const auto* const o = said ? std::get_if<Offer>(&*said) : nullptr; o && o->place == Place::clipboard && !o->types.empty()) {
                offered = true;
                c.send(Ask{o->number, "text/plain;charset=utf-8"});
            } else if (const auto* const g = said ? std::get_if<Give>(&*said) : nullptr) given = *g;
        }
    });
    expect(fatal(pressed)) << "nobody pressed upon the window";
    expect(pasted == "ours") << pasted;
    expect((offered && given && given->there && given->bytes == 6u)) << came << (given ? std::format("given {} bytes", given->bytes) : "nothing given") << SDL_GetError();
}};

namespace {

// Whose a window is, as its X server has it: what a taskbar groups by.
struct Named : Checked {
    explicit Named(Checked& from) : Checked{std::move(from)} {}
    std::string belongs_to(std::uint32_t display) {
        struct Hint { char* name; char* group; };
        std::string out;
        there([&] {
            auto* const window = window_of(display);
            auto* const x11    = SDL_LoadObject("libX11.so.6");
            if (!window || !x11) return;
            const auto of  = SDL_GetWindowProperties(window);
            const auto asks = reinterpret_cast<int (*)(void*, unsigned long, Hint*)>(SDL_LoadFunction(x11, "XGetClassHint"));
            const auto frees = reinterpret_cast<int (*)(void*)>(SDL_LoadFunction(x11, "XFree"));
            Hint       hint{};
            if (asks && asks(SDL_GetPointerProperty(of, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr), static_cast<unsigned long>(SDL_GetNumberProperty(of, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0)), &hint) != 0) {
                out = hint.group;
                frees(hint.name), frees(hint.group);
            }
            SDL_UnloadObject(x11);
        });
        return out;
    }
};

// A gamepad nobody has in their hands.
struct Pretended_pad {
    SDL_JoystickID id { 0 };
    SDL_Joystick*  held { nullptr };
    Pretended_pad() {
        there([&] {
            SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");    // no window of these cases is typed to
            SDL_InitSubSystem(SDL_INIT_GAMEPAD);
            SDL_VirtualJoystickDesc is;
            SDL_INIT_INTERFACE(&is);
            is.type = SDL_JOYSTICK_TYPE_GAMEPAD, is.naxes = SDL_GAMEPAD_AXIS_COUNT, is.nbuttons = SDL_GAMEPAD_BUTTON_COUNT, is.name = "a pretended gamepad";
            id   = SDL_AttachVirtualJoystick(&is);
            held = SDL_OpenJoystick(id);
        });
    }
    ~Pretended_pad() { there([&] { SDL_CloseJoystick(held), SDL_DetachVirtualJoystick(id), SDL_QuitSubSystem(SDL_INIT_GAMEPAD); }); }
    void moves(int axis, std::int16_t to) { there([&] { SDL_SetJoystickVirtualAxis(held, axis, to); }); }
    void presses(int button, bool down) { there([&] { SDL_SetJoystickVirtualButton(held, button, down); }); }
};

}  // namespace

// X11 and Wayland have a window say whose it is, and only an X server says it again to who asks; of other systems the part is not stated.
UTest Windows__AWindowIsItsPrograms{"Windows.AWindowIsItsPrograms", tag{"display"}, clause{"HAL-DISPLAY-WINDOWS"}, [] {
    std::string         system;
    bool                states = false;
    conformance::Report report;
    with_windows([&](Checked& c) {
        there([&] { const char* const v = SDL_GetCurrentVideoDriver(); system = v ? v : ""; });
        states = c.user->does(part::program);
        Named named{c};
        if (system == "x11") report = conformance::check_program(named);
    });
    expect(states == (system == "x11" || system == "wayland")) << system;
    for (const auto& line : report.failed) expect(false) << line;
    expect(system != "x11" || report.held >= 3) << report.held;
}};

UTest Windows__AGamepadIsReadForWhoListens{"Windows.AGamepadIsReadForWhoListens", tag{"display"}, clause{"HAL-DISPLAY-WINDOWS"}, [] {
    with_windows([&](Checked& c) {
        const Pretended_pad nobodys;    // the system may have one as well
        auto& pad = const_cast<Pretended_pad&>(nobodys);
        pad.moves(SDL_GAMEPAD_AXIS_LEFTY, -9000);
        // It is there, though nobody has asked; what it is, and what it does, is said to who listens.
        std::uint32_t number = 0;
        bool early = false;
        expect(fatal(until<provider::There>(c, [&](const provider::There& t) { return number = t.number, t.device.name == "a pretended gamepad"; }).has_value()));
        pad.presses(SDL_GAMEPAD_BUTTON_SOUTH, true), pad.presses(SDL_GAMEPAD_BUTTON_SOUTH, false);
        while (auto m = c.user->wait(300ms)) {
            if (const auto* r = std::get_if<input::Report>(&*m)) early |= r->device == number;
            if (const auto* can = std::get_if<input::Capabilities>(&*m)) early |= can->device == number;
        }
        expect(!early);
        const auto says = [&](input::Event what) {
            return until<input::Report>(c, [&](const input::Report& r) { return r.device == number && std::ranges::contains(r.events | std::views::transform(input::Event::of), what); }).has_value();
        };
        c.send(input::Listens{input::kind::heard | input::kind::gamepad});
        expect(until<input::Capabilities>(c, [&](const input::Capabilities& can) { return can.device == number && can.kinds == input::kind::gamepad; }).has_value());
        expect(says({input::ev::abs, input::ev::abs_y, -9000})) << "how it stands is said to begin with";
        pad.presses(SDL_GAMEPAD_BUTTON_SOUTH, true);
        expect(says({input::ev::key, 0x130, 1}));
        // What is held is let go for who listens no more.
        c.send(input::Listens{});
        expect(says({input::ev::key, 0x130, 0}));
        pad.presses(SDL_GAMEPAD_BUTTON_SOUTH, false), pad.presses(SDL_GAMEPAD_BUTTON_EAST, true);
        bool late = false;
        while (auto m = c.user->wait(300ms))
            if (const auto* r = std::get_if<input::Report>(&*m)) late |= r->device == number;
        expect(!late);
    });
}};

// The memory of a picture is its program's again with `shown`, which draws the next there, over what the system has had from it: what a person sees is
// never what is being drawn. One that goes ahead lies elsewhere, and both are given back together.
UTest Windows__AMemoryIsGivenBackWithShown{"Windows.AMemoryIsGivenBackWithShown", tag{"display"}, clause{"HAL-DISPLAY-WINDOWS"}, [] {
    std::vector<std::string> wrong;
    with_windows([&](Checked& c) {
        const auto held = [&](bool b, std::string_view what) { if (!b) wrong.emplace_back(what); };
        constexpr std::uint32_t kWidth = 200, kHeight = 100;
        c.send(Open{.display = kOne, .title = "one", .width = kWidth, .height = kHeight});
        until<Display>(c, [](const Display&) { return true; });
        const auto unit = link::Shared::unit(), one = std::uint64_t{kWidth} * kHeight * 4, bytes = (one * 2 + unit - 1) / unit * unit;
        const auto memory = c.memory(bytes);
        c.send(provider::Memory{1, bytes});
        std::mt19937               random{11};
        std::vector<std::uint32_t> picture(std::size_t{kWidth} * kHeight);
        std::uint64_t              number = 0;
        const auto draws = [&](std::uint32_t place, std::vector<std::uint32_t> changed) {
            std::memcpy(memory.data() + one * place, picture.data(), one);
            c.send(Frame{.display = kOne, .number = ++number, .memory = 1, .offset = one * place, .stride = kWidth * 4, .width = kWidth, .height = kHeight, .changed = std::move(changed)});
        };
        const auto other = [&](std::uint32_t top) {
            for (std::size_t i = std::size_t{top} * kWidth; i < std::size_t{top + 20} * kWidth; ++i) picture[i] = random() & 0xffffffu;
            return std::vector<std::uint32_t>{0, top, kWidth, 20};
        };
        std::ranges::generate(picture, [&] { return random() & 0xffffffu; });
        draws(0, {});
        for (int i = 0; i < 60; ++i) {
            const bool ahead = i % 3 == 2 && std::ranges::contains(c.user->hello().parts, part::ahead);
            if (i) draws(0, other(static_cast<std::uint32_t>(i % 5) * 20));
            if (ahead) draws(1, other(static_cast<std::uint32_t>(i * 7 % 5) * 20));
            held(until<Shown>(c, [&](const Shown& s) { return s.number == number; }).has_value(), std::format("picture {} has an answer", number));
            std::ranges::fill(memory, std::byte{static_cast<unsigned char>(i)});    // it is the program's: whatever it writes
            if (const auto seen = looks_at(kOne, kWidth, kHeight); seen && *seen != picture) held(false, std::format("picture {} is seen as it was drawn", number));
        }
    });
    for (const auto& line : wrong) expect(false) << line;
}};

// A server of the test's own, with nobody's windows, and a user at windows upon it. Words for its process are `kill`'s.
void upon_a_server(const std::function<void(Checked&, const std::function<void(const char*)>&)>& does) {
    if (!said("")) skip("the system's own windows are tested");
    const auto starts = [](std::vector<const char*> words, SDL_ProcessIO out) {
        words.push_back(nullptr);
        const auto with = SDL_CreateProperties();
        SDL_SetPointerProperty(with, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, words.data());
        SDL_SetNumberProperty(with, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, out);
        auto* const made = SDL_CreateProcessWithProperties(with);
        SDL_DestroyProperties(with);
        return made;
    };
    SDL_Process* const server = starts({"Xvfb", "-displayfd", "1", "-screen", "0", "640x480x24", "-nolisten", "tcp"}, SDL_PROCESS_STDIO_APP);
    if (!server) skip("there is no Xvfb here");
    auto* const from = static_cast<SDL_IOStream*>(SDL_GetPointerProperty(SDL_GetProcessProperties(server), SDL_PROP_PROCESS_STDOUT_POINTER, nullptr));
    std::string number;
    for (int i = 0; i < 1000 && !number.ends_with('\n'); ++i) {
        char one = 0;
        if (from && SDL_ReadIO(from, &one, 1) == 1) number.push_back(one);
        else std::this_thread::sleep_for(10ms);
    }
    if (!number.ends_with('\n')) SDL_KillProcess(server, true), SDL_DestroyProcess(server), skip("the Xvfb here does not begin");
    number.pop_back();
    const auto process = std::to_string(SDL_GetNumberProperty(SDL_GetProcessProperties(server), SDL_PROP_PROCESS_PID_NUMBER, 0));
    const auto tells   = [&](const char* what) {
        auto* const kill = starts({"kill", what, process.c_str()}, SDL_PROCESS_STDIO_NULL);
        if (kill) SDL_WaitProcess(kill, true, nullptr), SDL_DestroyProcess(kill);
    };
    const char* const  had = std::getenv("DISPLAY");
    const std::string  before{had ? had : ""};
    SDL_setenv_unsafe("DISPLAY", (":" + number).c_str(), 1);
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "x11");
    std::string why;
    [&] {
        auto there = windows();
        if (!there) return void(why = there.error());
        auto ends = link::End::pair();
        std::jthread user{[&, end = ends->first] {
            auto met = client::Displays::at({end, nullptr});
            if (!met) return void(why = "nobody is met");
            Checked c{*std::move(met)};
            does(c, tells);
        }};
        ends->first.reset();
        display::serve(std::move(ends->second), **there);
    }();
    SDL_KillProcess(server, false), SDL_WaitProcess(server, true, nullptr), SDL_DestroyProcess(server);
    SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
    if (had) SDL_setenv_unsafe("DISPLAY", before.c_str(), 1);
    expect(why.empty()) << why;
}
// The picture of that number is said to be shown, or a later one is, within that time.
bool is_shown(Checked& c, std::uint64_t number, std::chrono::nanoseconds most) {
    for (const auto end = std::chrono::steady_clock::now() + most; std::chrono::steady_clock::now() < end;)
        if (const auto said = c.user->wait(std::max<std::chrono::nanoseconds>(end - std::chrono::steady_clock::now(), 1ms)); said)
            if (const auto* s = std::get_if<Shown>(&*said); s && s->number >= number) return true;
    return false;
}

// A server that is busy has not read a picture yet: it is not said to be shown, and the memory is not given back.
UTest Windows__WhatIsNotReadIsNotShown{"Windows.WhatIsNotReadIsNotShown", tag{"display"}, tag{"own-server"}, clause{"HAL-DISPLAY-WINDOWS"}, [] {
    std::vector<std::string> wrong;
    upon_a_server([&](Checked& c, const auto& tells) {
        const auto held = [&](bool b, std::string_view what) { if (!b) wrong.emplace_back(what); };
        c.send(Open{.display = kOne, .title = "one", .width = 64, .height = 48});
        until<Display>(c, [](const Display&) { return true; });
        const auto unit = link::Shared::unit(), one = std::uint64_t{64 * 48 * 4}, bytes = (one * 3 + unit - 1) / unit * unit;
        std::ranges::fill(c.memory(bytes), std::byte{0x40});
        c.send(provider::Memory{1, bytes});
        const auto draws = [&](std::uint64_t n) { c.send(Frame{.display = kOne, .number = n, .memory = 1, .offset = one * (n % 3), .stride = 64 * 4, .width = 64, .height = 48}); };
        for (std::uint64_t n = 1; n <= 12; n += 2) {
            draws(n);
            held(is_shown(c, n, 10s), std::format("picture {}", n));
            tells("-STOP");
            draws(n + 1);
            held(!is_shown(c, n + 1, 120ms), std::format("nobody has read picture {}", n + 1));
            if (n % 4 == 1) draws(++n + 1), held(!is_shown(c, n, 60ms), std::format("nor picture {}, which went ahead of it", n + 1));
            tells("-CONT");
            held(is_shown(c, n + 1, 10s), std::format("picture {} once it has", n + 1));
        }
    });
    for (const auto& line : wrong) expect(false) << line;
}};

// Nothing composes that screen: what another window covered is lost, and is read once more where it lies as that goes away, while the program draws
// the next there already. That may be seen half drawn; with the next it is whole, and each has its answer.
UTest Windows__WhatWasCoveredIsWholeWithTheNext{"Windows.WhatWasCoveredIsWholeWithTheNext", tag{"display"}, tag{"own-server"}, clause{"HAL-DISPLAY-WINDOWS"}, [] {
    std::vector<std::string> wrong;
    upon_a_server([&](Checked& c, const auto&) {
        const auto held = [&](bool b, std::string_view what) { if (!b) wrong.emplace_back(what); };
        constexpr std::uint32_t kWidth = 200, kHeight = 100;
        c.send(Open{.display = kOne, .title = "one", .width = kWidth, .height = kHeight});
        until<Display>(c, [](const Display&) { return true; });
        const auto unit = link::Shared::unit(), bytes = (std::uint64_t{kWidth} * kHeight * 4 + unit - 1) / unit * unit;
        const auto memory = c.memory(bytes);
        const auto pixels = std::span(reinterpret_cast<std::uint32_t*>(memory.data()), std::size_t{kWidth} * kHeight);
        c.send(provider::Memory{1, bytes});
        std::mt19937  random{5};
        std::uint64_t number = 0;
        const auto    draws  = [&](std::uint32_t top, std::uint32_t rows) {
            for (auto y = top; y < top + rows; ++y) {
                std::ranges::generate(pixels.subspan(std::size_t{y} * kWidth, kWidth), [&] { return random() & 0xffffffu; });
                if (y % 8 == 0) std::this_thread::sleep_for(100us);    // so that it is half drawn for a while
            }
            c.send(Frame{.display = kOne, .number = ++number, .memory = 1, .stride = kWidth * 4, .width = kWidth, .height = kHeight, .changed = {0, top, kWidth, rows}});
            held(is_shown(c, number, 2s), std::format("picture {} has its answer", number));
        };
        const auto is_seen = [&] {
            const auto seen = looks_at(kOne, kWidth, kHeight);
            return seen && std::ranges::equal(*seen, pixels);
        };
        draws(0, kHeight);
        held(is_seen(), "the first picture");
        int lost = 0;
        for (int i = 0; i < 20; ++i) {
            SDL_Window* over = nullptr;
            there([&] {
                int x = 0, y = 0;
                SDL_GetWindowPosition(window_of(kOne), &x, &y);
                over = SDL_CreateWindow("over", kWidth + 20, kHeight + 20, SDL_WINDOW_BORDERLESS | SDL_WINDOW_HIDDEN);
                SDL_SetWindowPosition(over, x - 10, y - 10), SDL_ShowWindow(over), SDL_RaiseWindow(over), SDL_SyncWindow(over);
            });
            draws(0, 40);
            if (!is_seen()) ++lost;
            there([&] { SDL_DestroyWindow(over); });
            for (std::uint32_t n = 0; n < 3; ++n) draws(40 + n * 20, 20);
            bool whole = is_seen();    // what it was read for anew may be under way
            for (int n = 0; n < 100 && !whole; ++n, whole = is_seen()) std::this_thread::sleep_for(5ms);
            held(whole, std::format("all of it is seen after it was covered, {}", i));
        }
        held(lost == 20, std::format("what is covered is lost, {} of 20", lost));
    });
    for (const auto& line : wrong) expect(false) << line;
}};
