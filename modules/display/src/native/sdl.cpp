// Displays that are windows of this system, by SDL: Win32, Cocoa, Wayland and X11 from one source.
//
// SDL is one for a program and its windows are of the thread that started it, so one of these lives at a time and all is done on
// the conversation's thread. While a person sizes a window some systems keep that thread; SDL then calls a watch, and the
// conversation goes on from there.
module;
#define SDL_MAIN_HANDLED 1
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include "keys.h"

module openhal.display.system;

import std;
import openhal.display.mac;
import openhal.display.wayland;
import openhal.display.x11;
import openhal.link.talk;
import mcpplibs.os.env;

namespace openhal::display {

namespace {

using input::Capabilities, input::Event;
using link::now;
using provider::Gone;
namespace ev = input::ev;

constexpr std::uint32_t    kKeyboard = 1, kPointer = 2, kTouch = 3, kPen = 4, kFirstGamepad = 5;    // devices
constexpr std::string_view kUriList = "text/uri-list", kText = "text/plain;charset=utf-8";
constexpr std::int32_t     kPressure = 4096, kFingers = 10;

struct Freed { void operator()(void* p) const { SDL_free(p); } };
struct Ended_with {
    void operator()(SDL_Cursor* c) const { SDL_DestroyCursor(c); }
    void operator()(SDL_Texture* t) const { SDL_DestroyTexture(t); }
    void operator()(SDL_Renderer* r) const { SDL_DestroyRenderer(r); }
    void operator()(SDL_Window* w) const { SDL_DestroyWindow(w); }
    void operator()(SDL_Surface* s) const { SDL_DestroySurface(s); }
};
template <class T> using Owned = std::unique_ptr<T, Ended_with>;

std::string why() {
    const std::string_view said = SDL_GetError();
    return said.empty() ? "SDL says no reason" : std::string(said);
}

// A window's name. An X library that comes with the program and finds no data for its locale converts none and says so to
// nobody: the window would be nameless in every list of the system's. So the name is said in UTF-8 as well, as it is.
void names(SDL_Window* window, const std::string& title) {
    SDL_SetWindowTitle(window, title.c_str());
    const auto  of      = SDL_GetWindowProperties(window);
    auto* const display = SDL_GetPointerProperty(of, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr);
    const auto  number  = static_cast<unsigned long>(SDL_GetNumberProperty(of, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0));
    if (!display || !number) return;
    static SDL_SharedObject* const library = SDL_LoadObject("libX11.so.6");
    if (!library) return;
    const auto atom   = reinterpret_cast<unsigned long (*)(void*, const char*, int)>(SDL_LoadFunction(library, "XInternAtom"));
    const auto change = reinterpret_cast<int (*)(void*, unsigned long, unsigned long, unsigned long, int, int, const unsigned char*, int)>(SDL_LoadFunction(library, "XChangeProperty"));
    if (atom && change) change(display, number, atom(display, "_NET_WM_NAME", 0), atom(display, "UTF8_STRING", 0), 8, 0, reinterpret_cast<const unsigned char*>(title.data()), static_cast<int>(title.size()));
}

// A key in the system's words: SDL's scancodes are the usages of a USB keyboard, and a few of its own.
std::uint16_t evdev_of(SDL_Scancode key) {
    if (key < std::size(kEvdevOfUsage)) return kEvdevOfUsage[key];
    switch (key) {
        case SDL_SCANCODE_MODE: return 100;
        case SDL_SCANCODE_SLEEP: return 142;
        case SDL_SCANCODE_WAKE: return 143;
        case SDL_SCANCODE_MEDIA_PLAY: return 207;
        case SDL_SCANCODE_MEDIA_PAUSE: return 201;
        case SDL_SCANCODE_MEDIA_RECORD: return 167;
        case SDL_SCANCODE_MEDIA_FAST_FORWARD: return 208;
        case SDL_SCANCODE_MEDIA_REWIND: return 168;
        case SDL_SCANCODE_MEDIA_NEXT_TRACK: return 163;
        case SDL_SCANCODE_MEDIA_PREVIOUS_TRACK: return 165;
        case SDL_SCANCODE_MEDIA_STOP: return 166;
        case SDL_SCANCODE_MEDIA_EJECT: return 161;
        case SDL_SCANCODE_MEDIA_PLAY_PAUSE: return 164;
        case SDL_SCANCODE_MEDIA_SELECT: return 226;
        case SDL_SCANCODE_AC_NEW: return 181;
        case SDL_SCANCODE_AC_OPEN: return 134;
        case SDL_SCANCODE_AC_CLOSE: return 206;
        case SDL_SCANCODE_AC_EXIT: return 174;
        case SDL_SCANCODE_AC_SAVE: return 234;
        case SDL_SCANCODE_AC_PRINT: return 210;
        case SDL_SCANCODE_AC_SEARCH: return 217;
        case SDL_SCANCODE_AC_HOME: return 172;
        case SDL_SCANCODE_AC_BACK: return 158;
        case SDL_SCANCODE_AC_FORWARD: return 159;
        case SDL_SCANCODE_AC_STOP: return 128;
        case SDL_SCANCODE_AC_REFRESH: return 173;
        case SDL_SCANCODE_AC_BOOKMARKS: return 156;
        default: return 0;
    }
}

constexpr std::array<std::uint16_t, SDL_GAMEPAD_AXIS_COUNT> kGamepadAxes{ev::abs_x, ev::abs_y, ev::abs_rx, ev::abs_ry, ev::abs_z, ev::abs_rz};
constexpr std::uint64_t kGamepadsAfter = 1'000'000'000;    // nanoseconds
constexpr std::array<std::uint16_t, SDL_GAMEPAD_BUTTON_COUNT> kGamepadButtons = [] {
    std::array<std::uint16_t, SDL_GAMEPAD_BUTTON_COUNT> b{};
    b[SDL_GAMEPAD_BUTTON_SOUTH] = 0x130, b[SDL_GAMEPAD_BUTTON_EAST] = 0x131, b[SDL_GAMEPAD_BUTTON_NORTH] = 0x133, b[SDL_GAMEPAD_BUTTON_WEST] = 0x134;
    b[SDL_GAMEPAD_BUTTON_LEFT_SHOULDER] = 0x136, b[SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER] = 0x137, b[SDL_GAMEPAD_BUTTON_BACK] = 0x13a, b[SDL_GAMEPAD_BUTTON_START] = 0x13b;
    b[SDL_GAMEPAD_BUTTON_GUIDE] = 0x13c, b[SDL_GAMEPAD_BUTTON_LEFT_STICK] = 0x13d, b[SDL_GAMEPAD_BUTTON_RIGHT_STICK] = 0x13e;
    b[SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1] = 0x2c5, b[SDL_GAMEPAD_BUTTON_LEFT_PADDLE1] = 0x2c4, b[SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2] = 0x2c7, b[SDL_GAMEPAD_BUTTON_LEFT_PADDLE2] = 0x2c6;
    return b;    // the cross is an axis (Linux's gamepad document), and what is left has no place in it
}();

// CSS's names.
constexpr std::pair<std::string_view, SDL_SystemCursor> kCursors[] = {
    {"default", SDL_SYSTEM_CURSOR_DEFAULT}, {"text", SDL_SYSTEM_CURSOR_TEXT}, {"vertical-text", SDL_SYSTEM_CURSOR_TEXT}, {"wait", SDL_SYSTEM_CURSOR_WAIT},
    {"progress", SDL_SYSTEM_CURSOR_PROGRESS}, {"crosshair", SDL_SYSTEM_CURSOR_CROSSHAIR}, {"cell", SDL_SYSTEM_CURSOR_CROSSHAIR}, {"pointer", SDL_SYSTEM_CURSOR_POINTER},
    {"move", SDL_SYSTEM_CURSOR_MOVE}, {"all-scroll", SDL_SYSTEM_CURSOR_MOVE}, {"grab", SDL_SYSTEM_CURSOR_MOVE}, {"grabbing", SDL_SYSTEM_CURSOR_MOVE},
    {"not-allowed", SDL_SYSTEM_CURSOR_NOT_ALLOWED}, {"no-drop", SDL_SYSTEM_CURSOR_NOT_ALLOWED}, {"nwse-resize", SDL_SYSTEM_CURSOR_NWSE_RESIZE},
    {"nesw-resize", SDL_SYSTEM_CURSOR_NESW_RESIZE}, {"ew-resize", SDL_SYSTEM_CURSOR_EW_RESIZE}, {"col-resize", SDL_SYSTEM_CURSOR_EW_RESIZE},
    {"ns-resize", SDL_SYSTEM_CURSOR_NS_RESIZE}, {"row-resize", SDL_SYSTEM_CURSOR_NS_RESIZE}, {"nw-resize", SDL_SYSTEM_CURSOR_NW_RESIZE},
    {"n-resize", SDL_SYSTEM_CURSOR_N_RESIZE}, {"ne-resize", SDL_SYSTEM_CURSOR_NE_RESIZE}, {"e-resize", SDL_SYSTEM_CURSOR_E_RESIZE},
    {"se-resize", SDL_SYSTEM_CURSOR_SE_RESIZE}, {"s-resize", SDL_SYSTEM_CURSOR_S_RESIZE}, {"sw-resize", SDL_SYSTEM_CURSOR_SW_RESIZE}, {"w-resize", SDL_SYSTEM_CURSOR_W_RESIZE}};

// Where the byte of a number of characters is, in UTF-8.
std::uint32_t byte_of(std::string_view text, int characters) {
    std::size_t at = 0;
    for (; at < text.size() && characters > 0; --characters)
        do ++at; while (at < text.size() && (static_cast<unsigned char>(text[at]) & 0xc0) == 0x80);
    return static_cast<std::uint32_t>(at);
}

// The files a list of addresses names (RFC 2483); what is no file here is left out.
std::vector<std::filesystem::path> files_of(std::string_view list) {
    std::vector<std::filesystem::path> out;
    for (const auto line : list | std::views::split('\n')) {
        std::string_view uri{line.begin(), line.end()};
        if (uri.ends_with('\r')) uri.remove_suffix(1);
        constexpr std::string_view kFile = "file://";
        if (!uri.starts_with(kFile)) continue;
        uri.remove_prefix(kFile.size());
        uri.remove_prefix(std::min(uri.find('/'), uri.size()));    // of this machine, or one that says so
        std::string path;
        for (std::size_t i = 0; i < uri.size(); ++i) {
            unsigned value = 0;
            if (uri[i] == '%' && i + 2 < uri.size() + 0 && std::from_chars(uri.data() + i + 1, uri.data() + i + 3, value, 16).ptr == uri.data() + i + 3) path += static_cast<char>(value), i += 2;
            else path += uri[i];
        }
        if (path.size() > 2 && path[0] == '/' && path[2] == ':') path.erase(0, 1);    // `/C:/...`
        if (!path.empty()) out.emplace_back(std::u8string(path.begin(), path.end()));
    }
    return out;
}

class Windows final : public Backend {
public:
    static Had open() {
        if (there_) return std::unexpected("the windows are another conversation's");
        SDL_SetMainReady();
        // Touches and pens are told as what they are; a closed window is no end of ours.
        for (const auto* hint : {SDL_HINT_TOUCH_MOUSE_EVENTS, SDL_HINT_PEN_MOUSE_EVENTS, SDL_HINT_PEN_TOUCH_EVENTS, SDL_HINT_MOUSE_TOUCH_EVENTS, SDL_HINT_QUIT_ON_LAST_WINDOW_CLOSE})
            SDL_SetHint(hint, "0");
        SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
        SDL_SetHint(SDL_HINT_VIDEO_X11_NET_WM_BYPASS_COMPOSITOR, "0");
        // What SDL finds wrong with itself is written, and nobody's screen has a question about it.
        SDL_SetAssertionHandler([](const SDL_AssertData* d, void*) {
            std::println(std::cerr, "openhal-display: SDL does not hold `{}` in {}", d->condition, d->function);
            return SDL_ASSERTION_ALWAYS_IGNORE;
        }, nullptr);
        if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) return std::unexpected(std::format("no windows: {}", why()));
        std::unique_ptr<Windows> made{new Windows};
        made->woken_event_ = SDL_RegisterEvents(1);
        // SDL's memory of a window is a renderer's texture as well, unless it is told otherwise.
        if (made->in_memory(true)) SDL_SetHint(SDL_HINT_FRAMEBUFFER_ACCELERATION, "0");
        if (made->woken_event_ == 0) return std::unexpected("SDL has no event for us");
        return made;
    }
    ~Windows() override {
        SDL_RemoveEventWatch(&Windows::watched, this);
        SDL_ClearClipboardData();
        SDL_SetX11EventHook(nullptr, nullptr), shares_.reset(), compositor_.reset();
        windows_.clear(), dead_.clear(), gamepads_.clear(), cursors_.clear(), waits_.reset();
        SDL_QuitSubSystem(SDL_INIT_VIDEO | (gamepads_there_ ? SDL_INIT_GAMEPAD : 0));
        there_ = false;
    }

    std::vector<std::string> parts() const override {
        std::vector<std::string> out;
        for (const auto part : {part::hosted, part::pointers, part::text, part::exchange, part::drop, input::part::input, input::part::gamepad, input::part::listens, input::part::layout}) out.emplace_back(part);
        if (names_programs()) out.emplace_back(part::program);
        if (chooses()) out.emplace_back(part::pick);
        if (in_memory(true) || has_layers() || compositor()) out.emplace_back(part::ahead);    // a picture is the window's as it comes
        out.emplace_back(part::returns);    // it was copied from its memory, or read there, before it is said to be shown
        return out;
    }

    // A picture the system reads in its program's memory is mapped by nobody here.
    bool copies() const override { return shares() != nullptr || compositor() != nullptr; }

    void begin(Talk& talk) override {
        talk_ = &talk;
        const auto device = [](std::string_view id, std::string_view name) { return openhal::Device{.kind = openhal::Kind::Input, .id = std::string(id), .name = std::string(name)}; };
        const std::vector<std::uint32_t> across{ev::abs_x, 0, input::kAxisMost, ev::abs_y, 0, input::kAxisMost};
        talk.there(kKeyboard, device("keyboard", "the keyboards of this system"), Capabilities{.device = kKeyboard, .kinds = input::kind::keyboard});
        talk.there(kPointer, device("pointer", "the pointer of this system"), Capabilities{.device = kPointer, .kinds = input::kind::pointer, .axes = across});
        layout();
        looks();
        gamepads_due_ = now() + kGamepadsAfter;
        clipboard();
        SDL_AddEventWatch(&Windows::watched, this);
    }

    void frame(std::uint32_t display, std::uint64_t number, Picture picture, std::vector<Rect> changed) override {
        auto& w = windows_.at(display);
        w.waits = number, w.put = false;
        const auto width = static_cast<int>(picture.width), height = static_cast<int>(picture.height);
        if (!w.renderer) return keeps(w, std::move(picture), changed);
        if (!w.texture || w.texture->w != width || w.texture->h != height) {
            w.texture.reset(SDL_CreateTexture(w.renderer.get(), SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, width, height));
            if (!w.texture) return goes(display, std::format("a picture of {}x{} cannot be shown: {}", width, height, why()));
            SDL_SetTextureScaleMode(w.texture.get(), SDL_SCALEMODE_NEAREST);
            SDL_SetTextureBlendMode(w.texture.get(), w.framed ? SDL_BLENDMODE_NONE : SDL_BLENDMODE_BLEND_PREMULTIPLIED);
            changed = {{0, 0, width, height}};
        }
        for (const auto& r : changed) {
            const SDL_Rect where{r.x, r.y, r.width, r.height};
            SDL_UpdateTexture(w.texture.get(), &where, picture.at(r.x, r.y), static_cast<int>(picture.stride));
        }
        w.last = std::move(picture);
        if (std::exchange(w.fresh, false)) appears(w);    // with something to be seen
        draw(w);
    }

    void pointer(const Pointer& p, std::optional<Picture> picture) override {
        auto& w = windows_.at(p.display);
        w.cursor = nullptr, w.own_cursor.reset();
        if (picture) {
            // A system takes colours that are not multiplied by their opacity.
            const Owned<SDL_Surface> surface{SDL_CreateSurface(static_cast<int>(p.width), static_cast<int>(p.height), SDL_PIXELFORMAT_ARGB8888)};
            if (surface) {
                for (std::uint32_t y = 0; y < p.height; ++y) {
                    auto* const row = reinterpret_cast<std::uint32_t*>(static_cast<std::byte*>(surface->pixels) + static_cast<std::ptrdiff_t>(y) * surface->pitch);
                    picture->row(0, static_cast<std::int32_t>(y), {row, p.width});
                    for (std::uint32_t x = 0; x < p.width; ++x) {
                        const auto alpha = row[x] >> 24;
                        if (alpha == 0 || alpha == 255) continue;
                        const auto whole = [&](int shift) { return std::min(255u, ((row[x] >> shift & 255u) * 255u + alpha / 2) / alpha) << shift; };
                        row[x] = alpha << 24 | whole(16) | whole(8) | whole(0);
                    }
                }
                w.own_cursor.reset(SDL_CreateColorCursor(surface.get(), static_cast<int>(p.hot_x), static_cast<int>(p.hot_y)));
                w.cursor = w.own_cursor.get();
            }
        } else if (!p.name.empty()) {
            const auto at   = std::ranges::find(kCursors, p.name, &std::pair<std::string_view, SDL_SystemCursor>::first);
            const auto kind = at == std::end(kCursors) ? SDL_SYSTEM_CURSOR_DEFAULT : at->second;
            auto&      one  = cursors_[kind];
            if (!one) one.reset(SDL_CreateSystemCursor(kind));
            w.cursor = one.get();
        }
        if (under_ == p.display) show_pointer(w);
    }

    void set(const Set& s, std::optional<Picture> icon) override {
        auto& w      = windows_.at(s.display);
        auto* window = w.window.get();
        const auto density = SDL_GetWindowPixelDensity(window);
        const auto units   = [&](std::uint32_t pixels) { return static_cast<int>(std::lround(static_cast<float>(pixels) / (density > 0 ? density : 1.f))); };
        names(window, s.title);
        SDL_SetWindowMinimumSize(window, units(s.least_width), units(s.least_height));
        SDL_SetWindowMaximumSize(window, units(s.most_width), units(s.most_height));
        if (icon) {
            std::vector<std::uint32_t> pixels(std::size_t{icon->width} * icon->height);
            for (std::uint32_t y = 0; y < icon->height; ++y) icon->row(0, static_cast<std::int32_t>(y), std::span(pixels).subspan(std::size_t{y} * icon->width, icon->width));
            const Owned<SDL_Surface> surface{SDL_CreateSurfaceFrom(static_cast<int>(icon->width), static_cast<int>(icon->height), SDL_PIXELFORMAT_ARGB8888, pixels.data(), static_cast<int>(icon->width * 4))};
            if (surface) SDL_SetWindowIcon(window, surface.get());
        }
        const auto differs = [&](std::uint32_t flag) { return ((w.stands.flags ^ s.flags) & flag) != 0; };
        if (differs(is::whole_screen)) SDL_SetWindowFullscreen(window, (s.flags & is::whole_screen) != 0);
        if (differs(is::put_away)) (s.flags & is::put_away) ? SDL_MinimizeWindow(window) : SDL_RestoreWindow(window);
        if (differs(is::maximised)) (s.flags & is::maximised) ? SDL_MaximizeWindow(window) : SDL_RestoreWindow(window);
        if (s.width != 0 && s.height != 0 && !(s.flags & (is::maximised | is::whole_screen))) SDL_SetWindowSize(window, units(s.width), units(s.height));
        if (s.flags & is::before_others) SDL_RaiseWindow(window);
        stands(w);
    }

    void told(const Message& message) override {
        std::visit([this]<class M>(const M& m) { if constexpr (requires { does(m); }) does(m); }, message);
    }

    void wait() override {
        dead_.clear();
        if (gamepads_due_ && *gamepads_due_ <= now()) gamepads_there();
        const auto until = [&] {
            std::optional<std::uint64_t> first = gamepads_due_;
            const auto                   also  = [&](std::optional<std::uint64_t> due) { if (due) first = std::min(first.value_or(*due), *due); };
            for (const auto& [id, w] : windows_) also(w.presented.transform([](const auto& p) { return p.second; }));
            if (compositor_) also(compositor_->due());
            return first;
        }();
        const auto  at = now();
        const Sint32 most = !until ? -1 : *until <= at ? 0 : static_cast<Sint32>((*until - at + 999'999) / 1'000'000);
        // SDL sleeps before a window alone: without one it looks for something to do a thousand times a second.
        if (windows_.empty() && !waits_) waits_.reset(SDL_CreateWindow("", 1, 1, SDL_WINDOW_HIDDEN | SDL_WINDOW_UTILITY));
        SDL_Event e;
        if (SDL_WaitEventTimeout(&e, most))
            do happens(e); while (SDL_PollEvent(&e));
        chosen();
        if (compositor_) compositor_->looks(now());
        // What the system said it has read was counted, and no more: it may have said so in the middle of something that was done to a window.
        for (auto& [id, w] : windows_) tells(w);
        for (auto& [id, w] : windows_)
            if (w.presented && w.presented->second <= now()) {
                const auto [number, when] = *std::exchange(w.presented, std::nullopt);
                talk_->say(Shown{id, number, when});
            }
        // Typing was led out of all of our windows: what lies over their edge goes with it.
        if (std::exchange(left_, false) && !SDL_GetKeyboardFocus()) dismiss({}, "another window is typed to");
    }

    void wake() override {
        if (woken_.exchange(true)) return;
        SDL_Event e{};
        e.type = woken_event_;
        if (!SDL_PushEvent(&e)) woken_ = false;
    }

private:
    // Whether a window has its picture in memory of its own: pictures are copied there then, and no library of a graphics card is
    // loaded for them, which takes longer than all else of opening a window. What is seen through a window on Windows is a renderer's alone.
    static bool in_memory(bool framed) {
        const char* const      v = SDL_GetCurrentVideoDriver();
        const std::string_view system{v ? v : ""};
        return system == "x11" || system == "dummy" || (system == "windows" && framed);
    }

    struct Window {
        std::uint32_t                                        id { 0 }, of { 0 };
        As                                                   as { As::window };
        display::State                                       stands;
        bool                                                 framed { true }, fresh { true };
        Owned<SDL_Window>                                    window;      // goes after what belongs to it
        std::unique_ptr<Layer>                               layer;       // on a Mac; the picture is what it has
        Owned<SDL_Renderer>                                  renderer;    // none: the picture is in the window's own memory
        Owned<SDL_Texture>                                   texture;
        Display                                              is;
        std::optional<Picture>                               last;        // what the texture or the window's memory holds, for when it is lost
        bool                                                 holds { false };    // the window's memory has it
        bool                                                 reads { false };    // the system reads the last one in its program's memory,
        std::uint32_t                                        reading { 0 };      // and is not through with so many
        bool                                                 resized { false };  // since the last one was put
        std::pair<int, int>                                  given;              // how large the window was for it, in pixels
        std::optional<std::uint64_t>                         waits;       // a frame that nobody saw yet,
        bool                                                 put { false };      // and whether it is with the system
        std::optional<std::pair<std::uint64_t, std::uint64_t>> presented; // one that is seen, and from when
        std::uint64_t                                        before { 0 };// when the last one was
        std::vector<std::uint32_t>                           areas;
        SDL_Cursor*                                          cursor { SDL_GetDefaultCursor() };
        Owned<SDL_Cursor>                                    own_cursor;
        float                                                rest_x { 0 }, rest_y { 0 };    // motion of less than a whole
    };
    // One nobody hears is known and not open: SDL looks at an open one a thousand times a second.
    struct Gamepad {
        SDL_JoystickID which;
        SDL_Gamepad*   pad;
        std::uint32_t  id;
        std::int32_t   cross_x { 0 }, cross_y { 0 };
        Gamepad(SDL_JoystickID w, SDL_Gamepad* p, std::uint32_t i) : which{w}, pad{p}, id{i} {}
        Gamepad(Gamepad&& o) noexcept : which{o.which}, pad{std::exchange(o.pad, nullptr)}, id{o.id}, cross_x{o.cross_x}, cross_y{o.cross_y} {}
        Gamepad& operator=(Gamepad&& o) noexcept { return std::swap(which, o.which), std::swap(pad, o.pad), std::swap(id, o.id), std::swap(cross_x, o.cross_x), std::swap(cross_y, o.cross_y), *this; }
        ~Gamepad() { closes(); }
        void closes() { if (pad) SDL_CloseGamepad(std::exchange(pad, nullptr)); cross_x = cross_y = 0; }
    };

    Windows() { there_ = true; }

    // ── a window ────────────────────────────────────────────────────

    // X11 and Wayland know a window by the name its program gives; macOS and Windows a program by how it was started.
    static bool names_programs() {
        const char* const v = SDL_GetCurrentVideoDriver();
        return v && (std::string_view{v} == "x11" || std::string_view{v} == "wayland");
    }
    void does(const Program& p) { SDL_SetAppMetadataProperty(SDL_PROP_APP_METADATA_IDENTIFIER_STRING, p.name.empty() ? nullptr : p.name.c_str()); }
    void does(const Open& o) {
        const auto properties = SDL_CreateProperties();
        const auto flag       = [&](const char* name, bool is) { SDL_SetBooleanProperty(properties, name, is); };
        const auto number     = [&](const char* name, Sint64 v) { SDL_SetNumberProperty(properties, name, v); };
        Window w{.id = o.display, .of = o.of, .as = o.as, .framed = o.framed};
        SDL_SetStringProperty(properties, SDL_PROP_WINDOW_CREATE_TITLE_STRING, o.title.c_str());
        flag(SDL_PROP_WINDOW_CREATE_HIDDEN_BOOLEAN, true);
        flag(SDL_PROP_WINDOW_CREATE_HIGH_PIXEL_DENSITY_BOOLEAN, true);
        flag(SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, !beside(o.as));
        flag(SDL_PROP_WINDOW_CREATE_BORDERLESS_BOOLEAN, !o.framed);
        flag(SDL_PROP_WINDOW_CREATE_TRANSPARENT_BOOLEAN, !o.framed);
        float scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
        if (const auto& at = beside_a_person(); at && o.as == As::window) {
            number(SDL_PROP_WINDOW_CREATE_X_NUMBER, at->x), number(SDL_PROP_WINDOW_CREATE_Y_NUMBER, at->y);
            if (const auto there = SDL_GetDisplayForPoint(&*at)) scale = SDL_GetDisplayContentScale(there);
        }
        if (const auto upon = windows_.find(o.of); upon != windows_.end() && o.as != As::window) {
            auto* const parent  = upon->second.window.get();
            const auto  density = SDL_GetWindowPixelDensity(parent);
            scale = SDL_GetWindowDisplayScale(parent) / density;
            SDL_SetPointerProperty(properties, SDL_PROP_WINDOW_CREATE_PARENT_POINTER, parent);
            if (o.as == As::modal) flag(SDL_PROP_WINDOW_CREATE_MODAL_BOOLEAN, true);
            if (beside(o.as)) {
                flag(o.as == As::tip ? SDL_PROP_WINDOW_CREATE_TOOLTIP_BOOLEAN : SDL_PROP_WINDOW_CREATE_MENU_BOOLEAN, true);
                flag(SDL_PROP_WINDOW_CREATE_FOCUSABLE_BOOLEAN, o.as == As::menu);
                number(SDL_PROP_WINDOW_CREATE_X_NUMBER, std::lround(static_cast<float>(static_cast<std::int32_t>(o.x)) / density));
                number(SDL_PROP_WINDOW_CREATE_Y_NUMBER, std::lround(static_cast<float>(static_cast<std::int32_t>(o.y)) / density));
            }
        }
        if (!(scale > 0)) scale = 1;
        number(SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, std::max(1l, std::lround(static_cast<float>(o.width) * scale)));
        number(SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, std::max(1l, std::lround(static_cast<float>(o.height) * scale)));
        w.window.reset(SDL_CreateWindowWithProperties(properties));
        if (!w.window && !o.framed) {    // a system that shows nothing through a window
            flag(SDL_PROP_WINDOW_CREATE_TRANSPARENT_BOOLEAN, false);
            w.window.reset(SDL_CreateWindowWithProperties(properties));
        }
        if (!w.window && beside(o.as)) {         // or that has no menus: a window by itself, where the menu would be
            int x = 0, y = 0;
            if (const auto upon = windows_.find(o.of); upon != windows_.end()) SDL_GetWindowPosition(upon->second.window.get(), &x, &y);
            number(SDL_PROP_WINDOW_CREATE_X_NUMBER, x + SDL_GetNumberProperty(properties, SDL_PROP_WINDOW_CREATE_X_NUMBER, 0));
            number(SDL_PROP_WINDOW_CREATE_Y_NUMBER, y + SDL_GetNumberProperty(properties, SDL_PROP_WINDOW_CREATE_Y_NUMBER, 0));
            SDL_ClearProperty(properties, SDL_PROP_WINDOW_CREATE_PARENT_POINTER);
            for (const auto* menu : {SDL_PROP_WINDOW_CREATE_MENU_BOOLEAN, SDL_PROP_WINDOW_CREATE_TOOLTIP_BOOLEAN}) flag(menu, false);
            w.window.reset(SDL_CreateWindowWithProperties(properties));
        }
        SDL_DestroyProperties(properties);
        if (w.window) w.layer = layer_of(w);
        const bool alone = w.layer || in_memory(o.framed) || compositor();
        if (w.window && !alone) w.renderer.reset(SDL_CreateRenderer(w.window.get(), nullptr));
        if (!w.window || (!w.renderer && !alone)) return talk_->say(Gone{o.display, std::format("no window can be made: {}", why())});
        names(w.window.get(), o.title);
        SDL_SetNumberProperty(SDL_GetWindowProperties(w.window.get()), "openhal.display", o.display);
        auto& there = windows_.emplace(o.display, std::move(w)).first->second;
        there.is = {.display = o.display, .origin = Origin::hosted};
        measured(there);
        const auto* monitor = SDL_GetDisplayName(SDL_GetDisplayForWindow(there.window.get()));
        talk_->there(o.display, {.kind = openhal::Kind::Display, .id = std::format("hosted-{}", o.display - kAskedFor), .name = monitor && *monitor ? monitor : "a window"}, there.is);
        stands(there);
    }

    void does(const Shut& s) { goes(s.display, "it was shut"); }

    // One goes, and what is of it before it. The window itself goes when nothing of SDL's is at work upon it.
    void goes(std::uint32_t id, std::string_view reason) {
        std::vector<std::uint32_t> upon;
        for (const auto& [other, w] : windows_)
            if (w.of == id) upon.push_back(other);
        for (const auto other : upon) goes(other, reason);
        auto node = windows_.extract(id);
        if (!node) return;
        if (shares_) shares_->gone(x11_of(node.mapped()));
        if (compositor_) compositor_->gone(surface_of(node.mapped()));
        SDL_HideWindow(node.mapped().window.get());
        if (under_ == id) {
            talk_->let_go(kPointer, now());
            talk_->over(kPointer, 0, now());
            under_ = 0;
        }
        dead_.push_back(std::move(node.mapped()));
        talk_->say(Gone{id, std::string(reason)});
    }
    // All that lies beside another goes, but for `stays` and what those lie upon.
    void dismiss(std::set<std::uint32_t> stays, std::string_view reason) {
        std::vector<std::uint32_t> go;
        for (const auto& [id, w] : windows_)
            if (beside(w.as) && !stays.contains(id)) go.push_back(id);
        for (const auto id : go) goes(id, reason);
    }

    // Its size in pixels, its density, and how often the monitor it is on shows a picture; whether that is other than it was.
    bool measured(Window& w) {
        auto* const window = w.window.get();
        int         width = 0, height = 0;
        SDL_GetWindowSizeInPixels(window, &width, &height);
        const auto* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window));
        auto        is   = w.is;
        is.density = static_cast<std::uint32_t>(std::clamp(std::lround(SDL_GetWindowDisplayScale(window) * float(kDensity)), 60l, 600l));
        is.mode    = Mode{static_cast<std::uint32_t>(std::max(width, 1)), static_cast<std::uint32_t>(std::max(height, 1)),
                          mode && mode->refresh_rate > 0 ? static_cast<std::uint32_t>(std::lround(mode->refresh_rate * 1000)) : 60000u}.packed();
        is.modes   = {is.mode};
        const bool other = is.mode != w.is.mode || is.density != w.is.density;
        w.is = std::move(is);
        return other;
    }
    void sized(Window& w) {
        if (measured(w)) w.resized = !w.fresh, talk_->say(w.is);
    }

    void stands(Window& w) {
        const auto     f = SDL_GetWindowFlags(w.window.get());
        std::uint32_t flags = 0;
        if (f & SDL_WINDOW_INPUT_FOCUS) flags |= is::typed_to;
        if (f & SDL_WINDOW_MAXIMIZED) flags |= is::maximised;
        if (f & SDL_WINDOW_FULLSCREEN) flags |= is::whole_screen;
        if (f & SDL_WINDOW_MINIMIZED) flags |= is::put_away;
        if (w.fresh || !(f & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED | SDL_WINDOW_OCCLUDED))) flags |= is::seen;
        auto state = room_of(w);
        state.display = w.id, state.flags = flags;
        const auto same = [&](auto... each) { return ((w.stands.*each == state.*each) && ...); };
        using S = display::State;
        if (same(&S::display, &S::flags, &S::room_x, &S::room_y, &S::room_width, &S::room_height)) return;
        w.stands = state;
        talk_->say(state);
        if (w.waits && flags & is::seen) draw(w);
    }

    // What of its screen others may lie on, from its own top left in its pixels; without a size where windows are not told where they are.
    display::State room_of(const Window& w) {
        display::State none, state;
        const char*    system = SDL_GetCurrentVideoDriver();
        if (!system || std::string_view(system) == "wayland") return none;
        int x = 0, y = 0;
        for (const auto* on = &w; on;) {    // what lies beside another says its place upon it
            int left = 0, top = 0;
            if (!SDL_GetWindowPosition(on->window.get(), &left, &top)) return none;
            x += left, y += top;
            const auto other = beside(on->as) && SDL_GetWindowParent(on->window.get()) ? windows_.find(on->of) : windows_.end();
            on = other == windows_.end() ? nullptr : &other->second;
        }
        const auto monitor = SDL_GetDisplayForWindow(w.window.get());
        SDL_Rect   all{};
        const bool whole = (SDL_GetWindowFlags(w.window.get()) & SDL_WINDOW_FULLSCREEN) != 0;
        if (!(whole ? SDL_GetDisplayBounds(monitor, &all) : SDL_GetDisplayUsableBounds(monitor, &all)) || all.w <= 0 || all.h <= 0) return none;
        const auto pixels = [density = SDL_GetWindowPixelDensity(w.window.get())](int n) { return static_cast<std::uint32_t>(static_cast<std::int32_t>(std::lround(static_cast<float>(n) * density))); };
        state.room_x = pixels(all.x - x), state.room_y = pixels(all.y - y), state.room_width = pixels(all.w), state.room_height = pixels(all.h);
        return state;
    }

    static void* of_xlib(const char* name) {
        // libX11 itself may have what joins it with xcb, or a library beside it.
        static const std::array libraries{SDL_LoadObject("libX11.so.6"), SDL_LoadObject("libXext.so.6"), SDL_LoadObject("libX11-xcb.so.1")};
        for (auto* const each : libraries)
            if (auto* const at = each ? SDL_LoadFunction(each, name) : nullptr) return reinterpret_cast<void*>(at);
        return nullptr;
    }
    // `OPENHAL_OPEN_AT=x,y`, for what runs beside a person's work, as a check does: a window opens there, in the system's own numbers, and the
    // person's keys stay where they are.
    static const std::optional<SDL_Point>& beside_a_person() {
        static const auto at = [] -> std::optional<SDL_Point> {
            const auto* const said = std::getenv("OPENHAL_OPEN_AT");
            SDL_Point         p{};
            if (!said) return std::nullopt;
            const std::string_view all{said};
            const auto             first = std::from_chars(all.begin(), all.end(), p.x);
            if (first.ec != std::errc{} || first.ptr == all.end() || *first.ptr != ',' || std::from_chars(first.ptr + 1, all.end(), p.y).ec != std::errc{}) return std::nullopt;
            SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0");
            return p;
        }();
        return at;
    }
    // The first time, with something to be seen.
    static void appears(const Window& w) {
        auto* const window = w.window.get();
        if (const auto props = SDL_GetWindowProperties(window); beside_a_person())    // SDL does not heed its hint upon X11
            if (auto* const display = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr))
                leaves_the_keyboard(display, static_cast<unsigned long>(SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0)), &of_xlib);
        SDL_ShowWindow(window);
    }
    // A picture into the window's own memory: what changed where it has the one before, else all of it. Where nobody sees the
    // window it is taken, and shown when somebody does.
    void keeps(Window& w, Picture picture, std::vector<Rect> changed) {
        w.last = std::move(picture);
        if (w.layer) return lays(w, changed);
        if (std::exchange(w.fresh, false)) w.holds = false, appears(w);
        if (!(w.stands.flags & is::seen)) return void(w.holds = false);
        if (compositor()) return gives(w, changed);
        if (is_read_there(w, changed)) return;
        auto* const memory = memory_of(w);
        if (!memory) return goes(w.id, std::format("no picture can be shown: {}", why()));
        if (!w.holds) return draw(w);
        // A window may be smaller than its picture, for a program that has not drawn for its new size yet.
        for (auto& r : changed) r.width = std::min(r.x + r.width, memory->w) - r.x, r.height = std::min(r.y + r.height, memory->h) - r.y;
        std::erase_if(changed, [](const Rect& r) { return r.width <= 0 || r.height <= 0; });
        for (const auto& r : changed) copies(w, *memory, r);
        shows(w, changed);
    }
    // … or what a layer of the window has, whatever is done to the window after that: nobody draws it again.
    static bool has_layers() {
        const auto* const system = SDL_GetCurrentVideoDriver();
        const auto* const way    = SDL_GetHint(SDL_HINT_RENDER_DRIVER);
        return system && std::string_view(system) == "cocoa" && !(way && *way);    // who names a renderer has it
    }
    static std::unique_ptr<Layer> layer_of(const Window& w) {
        if (!has_layers()) return nullptr;
        static const std::array libraries{SDL_LoadObject("/System/Library/Frameworks/QuartzCore.framework/QuartzCore"), SDL_LoadObject("/System/Library/Frameworks/IOSurface.framework/IOSurface"),
                                          SDL_LoadObject("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics"), SDL_LoadObject("/usr/lib/libobjc.A.dylib")};
        int width = 0, height = 0;
        SDL_GetWindowSize(w.window.get(), &width, &height);
        return Layer::upon(SDL_GetPointerProperty(SDL_GetWindowProperties(w.window.get()), SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, nullptr), width, height, w.framed, [](const char* name) -> void* {
            for (auto* const each : libraries)
                if (auto* const at = each ? SDL_LoadFunction(each, name) : nullptr) return reinterpret_cast<void*>(at);
            return nullptr;
        });
    }
    void lays(Window& w, std::span<const Rect> changed) {
        int width = 0, height = 0;
        SDL_GetWindowSize(w.window.get(), &width, &height);
        if (!w.layer->puts(*w.last, changed, width, height, SDL_GetWindowPixelDensity(w.window.get()))) return goes(w.id, "the system has no memory for its picture");
        if (std::exchange(w.fresh, false)) appears(w);    // it opens with its picture
        if (w.stands.flags & is::seen) seen(w);
    }
    // … or read by the system where it is, which then says so. A picture smaller than its window leaves something to be black, and is
    // put the other way, as the first of another size is: who sizes the window waits for SDL to have shown one.
    bool is_read_there(Window& w, std::span<const Rect> changed = {}) {
        if (!shares() || !w.last || std::exchange(w.resized, false)) return w.reads = false;
        if (w.reads && changed.empty()) return seen(w), true;
        int width = 0, height = 0;
        SDL_GetWindowSizeInPixels(w.window.get(), &width, &height);
        const auto format = SDL_GetWindowPixelFormat(w.window.get());
        const auto depth = format == SDL_PIXELFORMAT_XRGB8888 ? 24u : format == SDL_PIXELFORMAT_ARGB8888 ? 32u : 0u;
        const Rect all{0, 0, static_cast<std::int32_t>(w.last->width), static_cast<std::int32_t>(w.last->height)};
        // What the window had of another way is not what changed since the one before.
        if (!depth || width > all.width || height > all.height || !shares_->puts(x11_of(w), depth, *w.last, w.reads ? changed : std::span(&all, 1))) return w.reads = false;
        w.holds = false, ++w.reading;
        seen(w);
        if (SDL_WindowHasSurface(w.window.get())) SDL_DestroyWindowSurface(w.window.get());
        return w.reads = true;
    }
    // … or by a compositor of Wayland's, which says so as well. One that has not within two pictures of the monitor's keeps it.
    void gives(Window& w, std::span<const Rect> changed) {
        const auto [width, height] = w.given = pixels_of(w);
        const auto way             = compositor_->puts(surface_of(w), *w.last, changed, width, height, w.framed, now() + 2'000'000'000'000ull / std::max(Mode::of(w.is.mode).refresh, 1000u));
        if (way == Compositor::Way::none) return goes(w.id, "there is no memory for its picture");
        if (way == Compositor::Way::read_there) ++w.reading;
        seen(w);
    }
    static std::pair<int, int> pixels_of(const Window& w) {
        int width = 0, height = 0;
        SDL_GetWindowSizeInPixels(w.window.get(), &width, &height);
        return {width, height};
    }
    static void* surface_of(const Window& w) { return SDL_GetPointerProperty(SDL_GetWindowProperties(w.window.get()), SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr); }
    Compositor* compositor() const {
        if (std::exchange(looked_, true)) return compositor_.get();
        const auto* const system = SDL_GetCurrentVideoDriver();
        const auto* const way    = SDL_GetHint(SDL_HINT_RENDER_DRIVER);
        if (!system || std::string_view(system) != "wayland" || (way && *way)) return nullptr;    // who names a renderer has it
        static SDL_SharedObject* const library = SDL_LoadObject("libwayland-client.so.0");
        if (!library) return nullptr;
        compositor_ = Compositor::upon(SDL_GetPointerProperty(SDL_GetGlobalProperties(), SDL_PROP_GLOBAL_VIDEO_WAYLAND_WL_DISPLAY_POINTER, nullptr),
                                       [](const char* name) { return reinterpret_cast<void*>(SDL_LoadFunction(library, name)); }, [self = const_cast<Windows*>(this)](void* surface) {
                                           for (auto& [id, w] : self->windows_)
                                               if (w.reading && surface_of(w) == surface) --w.reading;
                                           self->wake();    // SDL sleeps on else
                                       });
        return compositor_.get();
    }
    mutable std::unique_ptr<Compositor> compositor_;
    mutable bool                        looked_ { false };

    static unsigned long x11_of(const Window& w) { return static_cast<unsigned long>(SDL_GetNumberProperty(SDL_GetWindowProperties(w.window.get()), SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0)); }
    // What an X server of this machine reads by itself; asked for as the first memory comes, when there is a window.
    Shares* shares() const {
        if (asked_ || windows_.empty()) return shares_.get();
        asked_ = true;
        if (const std::string_view system = SDL_GetCurrentVideoDriver(); system != "x11") return nullptr;
        auto* const display = SDL_GetPointerProperty(SDL_GetWindowProperties(windows_.begin()->second.window.get()), SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr);
        shares_ = Shares::upon(display, &of_xlib);
        if (shares_) SDL_SetX11EventHook(&Windows::x11, const_cast<Windows*>(this));
        return shares_.get();
    }
    static bool SDLCALL x11(void* self, XEvent* event) {
        auto& all = *static_cast<Windows*>(self);
        const auto window = all.shares_ ? all.shares_->read_by(event) : std::nullopt;
        if (!window) return true;
        for (auto& [id, w] : all.windows_)
            if (w.reading && x11_of(w) == *window) --w.reading;
        all.wake();    // SDL sleeps on else
        return false;
    }
    mutable std::unique_ptr<Shares> shares_;
    mutable bool                    asked_ { false };

    // The memory of the window as large as it is now; SDL keeps one of the size it had, which is not to be sent (X11 ends a
    // program that asks for more than there is). One made anew has no picture.
    SDL_Surface* memory_of(Window& w) {
        auto* const window = w.window.get();
        int         width = 0, height = 0;
        SDL_GetWindowSizeInPixels(window, &width, &height);
        auto* memory = SDL_GetWindowSurface(window);
        if (memory && (memory->w != width || memory->h != height)) SDL_DestroyWindowSurface(window), memory = SDL_GetWindowSurface(window);
        if (memory && !SDL_GetBooleanProperty(SDL_GetSurfaceProperties(memory), kHolds, false)) w.holds = false;
        return memory;
    }
    static constexpr const char* kHolds = "openhal.holds";
    // What is within both. The pixels are blue, green, red and opacity, as a window's memory nearly always is.
    static void copies(const Window& w, SDL_Surface& memory, Rect r) {
        const bool held = SDL_MUSTLOCK(&memory) && SDL_LockSurface(&memory);
        auto*      to   = static_cast<std::byte*>(memory.pixels) + static_cast<std::ptrdiff_t>(r.y) * memory.pitch + static_cast<std::ptrdiff_t>(r.x) * SDL_BYTESPERPIXEL(memory.format);
        if (memory.format == SDL_PIXELFORMAT_ARGB8888 || memory.format == SDL_PIXELFORMAT_XRGB8888)
            for (auto y = r.y; y < r.y + r.height; ++y, to += memory.pitch) w.last->row(r.x, y, {reinterpret_cast<std::uint32_t*>(to), static_cast<std::size_t>(r.width)});
        else {
            std::vector<std::uint32_t> row(static_cast<std::size_t>(r.width));
            for (auto y = r.y; y < r.y + r.height; ++y, to += memory.pitch)
                if (w.last->row(r.x, y, row)) SDL_ConvertPixels(r.width, 1, SDL_PIXELFORMAT_ARGB8888, row.data(), r.width * 4, memory.format, to, memory.pitch);
        }
        if (held) SDL_UnlockSurface(&memory);
    }
    // … and from there to where it is seen. What is asked beyond the memory ends a program of X11.
    void shows(Window& w, const std::vector<Rect>& changed) {
        std::vector<SDL_Rect> parts;
        for (const auto& r : changed) parts.push_back({r.x, r.y, r.width, r.height});
        if (!parts.empty()) SDL_UpdateWindowSurfaceRects(w.window.get(), parts.data(), static_cast<int>(parts.size()));
        seen(w);
    }

    void draw(Window& w) {
        if (!(w.stands.flags & is::seen) || w.fresh) return;
        if (w.layer) return w.waits ? seen(w) : void();    // it has it still
        if (compositor_) {
            if (!w.last) return;
            // It has the last one still, unless that was never given to it, or was for a window of another size.
            if ((!w.waits || w.put) && w.given == pixels_of(w)) return compositor_->stays(surface_of(w));
            const Rect all{0, 0, static_cast<std::int32_t>(w.last->width), static_cast<std::int32_t>(w.last->height)};
            return gives(w, {&all, 1});
        }
        if (!w.renderer) {
            // All of it: what was there may be gone.
            w.reads = false;
            if (is_read_there(w)) return;
            auto* const memory = memory_of(w);
            if (!memory) return;
            if (!w.holds) {
                // What the picture does not cover is black, or nothing where the user has the border.
                SDL_FillSurfaceRect(memory, nullptr, SDL_MapSurfaceRGBA(memory, 0, 0, 0, w.framed ? 255 : 0));
                if (w.last) copies(w, *memory, {0, 0, std::min(static_cast<std::int32_t>(w.last->width), memory->w), std::min(static_cast<std::int32_t>(w.last->height), memory->h)});
                w.holds = true;
                SDL_SetBooleanProperty(SDL_GetSurfaceProperties(memory), kHolds, true);
            }
            return shows(w, {{0, 0, memory->w, memory->h}});
        }
        auto* const r = w.renderer.get();
        SDL_SetRenderDrawColor(r, 0, 0, 0, w.framed ? 255 : 0);
        SDL_RenderClear(r);
        if (w.texture) {
            const SDL_FRect where{0, 0, static_cast<float>(w.texture->w), static_cast<float>(w.texture->h)};
            SDL_RenderTexture(r, w.texture.get(), nullptr, &where);
        }
        SDL_RenderPresent(r);
        seen(w);
    }
    // The last picture is with the system.
    void seen(Window& w) {
        w.put = true;
        tells(w);
    }
    // … and is seen once the system has read every one that it was to read in its program's memory: that is the program's again with this.
    void tells(Window& w) {
        if (!w.waits || !w.put || w.reading) return;
        if (w.presented) return void(w.presented->first = *std::exchange(w.waits, std::nullopt));    // one ahead is seen where the one before it would have been
        // It is told when the monitor shows its next picture, so that nobody draws faster than can be seen.
        const auto period = 1'000'000'000'000ull / std::max(Mode::of(w.is.mode).refresh, 1000u);
        w.before    = std::max<std::uint64_t>(now(), w.before + period);
        w.presented = {*std::exchange(w.waits, std::nullopt), w.before};
    }

    void does(const Areas& a) {
        auto& w = windows_.at(a.display);
        w.areas = a.areas;
        SDL_SetWindowHitTest(w.window.get(), w.areas.empty() ? nullptr : &Windows::touched, &w);
    }
    static SDL_HitTestResult SDLCALL touched(SDL_Window* window, const SDL_Point* at, void* of) {
        const auto& w       = *static_cast<const Window*>(of);
        const auto  density = SDL_GetWindowPixelDensity(window);
        const auto  x = static_cast<std::int32_t>(static_cast<float>(at->x) * density), y = static_cast<std::int32_t>(static_cast<float>(at->y) * density);
        for (std::size_t i = 0; i + 5 <= w.areas.size(); i += 5) {
            const auto in = rects_of(std::span(w.areas).subspan(i + 1, 4)).front();
            if (x < in.x || y < in.y || x >= in.x + in.width || y >= in.y + in.height) continue;
            const auto what = w.areas[i];
            // Its own buttons a user presses itself.
            return what == area::move ? SDL_HITTEST_DRAGGABLE : what <= area::left ? static_cast<SDL_HitTestResult>(SDL_HITTEST_RESIZE_TOPLEFT + (what - area::top_left)) : SDL_HITTEST_NORMAL;
        }
        return SDL_HITTEST_NORMAL;
    }
    void does(const Menu& m) {
        auto* const window  = windows_.at(m.display).window.get();
        const auto  density = SDL_GetWindowPixelDensity(window);
        SDL_ShowWindowSystemMenu(window, static_cast<int>(static_cast<float>(m.x) / density), static_cast<int>(static_cast<float>(m.y) / density));
    }
    void does(const Hold& h) {
        auto* const window = windows_.at(h.display).window.get();
        SDL_SetWindowRelativeMouseMode(window, h.pointer);
        SDL_SetWindowKeyboardGrab(window, h.keys);
    }

    // ── what passes between the two systems ─────────────────────────

    void does(const Typing& t) {
        auto* const window = windows_.at(t.display).window.get();
        if (!t.wanted) return void(SDL_StopTextInput(window));
        const auto density = SDL_GetWindowPixelDensity(window);
        const auto units   = [&](std::uint32_t v) { return static_cast<int>(static_cast<float>(static_cast<std::int32_t>(v)) / density); };
        const SDL_Rect where{units(t.x), units(t.y), std::max(units(t.width), 1), std::max(units(t.height), 1)};
        SDL_SetTextInputArea(window, &where, 0);
        if (SDL_TextInputActive(window)) return;
        const auto properties = SDL_CreateProperties();
        const auto type = t.purpose == Purpose::secret ? SDL_TEXTINPUT_TYPE_TEXT_PASSWORD_HIDDEN
                        : t.purpose == Purpose::number ? SDL_TEXTINPUT_TYPE_NUMBER
                        : t.purpose == Purpose::address ? SDL_TEXTINPUT_TYPE_TEXT_EMAIL : SDL_TEXTINPUT_TYPE_TEXT;
        SDL_SetNumberProperty(properties, SDL_PROP_TEXTINPUT_TYPE_NUMBER, type);
        SDL_SetBooleanProperty(properties, SDL_PROP_TEXTINPUT_MULTILINE_BOOLEAN, t.purpose == Purpose::lines);
        SDL_StartTextInputWithProperties(window, properties);
        SDL_DestroyProperties(properties);
    }

    // What the system's clipboard holds, where that is not our user's.
    void clipboard() {
        std::size_t count = 0;
        const std::unique_ptr<char*, Freed> types{SDL_GetClipboardMimeTypes(&count)};
        Offer offer{.place = Place::clipboard, .number = clipboard_ = ++numbers_};
        for (std::size_t i = 0; types && i < count; ++i) offer.types.emplace_back(types.get()[i]);
        if (offer.types.empty() && SDL_HasClipboardText()) offer.types.emplace_back(kText);
        talk_->say(offer);
    }
    void does(const Offer& o) {
        users_ = o.number;
        std::vector<const char*> types;
        for (const auto& t : o.types) types.push_back(t.c_str());
        if (types.empty()) return void(SDL_ClearClipboardData());
        // On macOS SDL takes one kind of data alone, where that is this text, for a call of SDL_SetClipboardText, and what is given to
        // the callback for the text itself: this object's bytes would be there for every program to read. Of two it asks the callback.
        only_text_ = types.size() == 1 && o.types.front() == kText;
        if (only_text_) types.push_back("text/plain");
        SDL_SetClipboardData(&Windows::pasted, nullptr, this, types.data(), types.size());
    }
    // Another program wants what our user has: it is asked for, and waited for.
    static const void* SDLCALL pasted(void* of, const char* type, std::size_t* size) {
        auto& self = *static_cast<Windows*>(of);
        *size = 0;
        if (!type) return nullptr;
        self.given_ = self.talk_->ask(self.users_, self.only_text_ ? kText : std::string_view{type}, std::chrono::seconds{3}).value_or(std::vector<std::byte>{});
        *size = self.given_.size();
        return self.given_.data();
    }
    void does(const Ask& a) {
        if (const auto at = dropped_.find(a.number); at != dropped_.end()) {
            if (a.type == kUriList) return say_files(*talk_, a.number, at->second.files);
            return say_bytes(*talk_, a.number, a.type, a.type == kText ? std::optional(std::as_bytes(std::span(at->second.text))) : std::nullopt);
        }
        std::size_t size = 0;
        const std::unique_ptr<void, Freed> held{a.number == clipboard_ ? SDL_GetClipboardData(a.type.c_str(), &size) : nullptr};
        const auto bytes = std::span(static_cast<const std::byte*>(held.get()), held ? size : 0);
        if (a.type == kUriList) return say_files(*talk_, a.number, files_of({reinterpret_cast<const char*>(bytes.data()), bytes.size()}));
        say_bytes(*talk_, a.number, a.type, held ? std::optional(bytes) : std::nullopt);
    }

    struct Dropped { std::vector<std::filesystem::path> files; std::string text; };
    void drops(const SDL_DropEvent& e) {
        auto* const w = window_of(e.windowID);
        if (!w) return;
        const auto [x, y] = place(*w, e.x, e.y);
        Offer offer{.place = Place::over, .number = dropping_, .display = w->id, .x = static_cast<std::uint32_t>(x), .y = static_cast<std::uint32_t>(y)};
        switch (e.type) {
            case SDL_EVENT_DROP_BEGIN:
                dropped_.clear();    // the one before is no longer good
                dropping_ = ++numbers_;
                dropped_[dropping_];
                return;
            case SDL_EVENT_DROP_POSITION:
                offer.types = {std::string(kUriList), std::string(kText)};    // which of them is not told before it is dropped
                return talk_->say(offer);
            case SDL_EVENT_DROP_FILE:
                if (e.data) dropped_[dropping_].files.emplace_back(std::u8string(reinterpret_cast<const char8_t*>(e.data)));
                return;
            case SDL_EVENT_DROP_TEXT:
                if (e.data) dropped_[dropping_].text += e.data;
                return;
            default: {
                const auto& all = dropped_[dropping_];
                if (!all.files.empty()) offer.types.emplace_back(kUriList);
                if (!all.text.empty()) offer.types.emplace_back(kText);
                offer.dropped = !offer.types.empty();
                talk_->say(offer);
            }
        }
    }

    // Linux's chooser is a program, which may not be there.
    static bool chooses() {
        const auto* const driver = SDL_GetPlatform();
        return std::string_view(driver) != "Linux" || mcpplibs::os::env::find_executable("zenity").has_value();
    }
    struct Choice {
        Windows*                                                  self;
        std::uint64_t                                             number;
        What                                                      what;
        std::vector<std::pair<std::string, std::string>>          endings;
        std::vector<SDL_DialogFileFilter>                         filters;
        std::string                                               title, name;
        std::vector<std::filesystem::path>                        files;
    };
    void does(const Pick& p) {
        auto choice = std::make_unique<Choice>(Choice{.self = this, .number = p.number, .what = p.what, .title = p.title, .name = p.name});
        for (const auto& e : p.endings) {
            auto ending = e.starts_with('.') ? e.substr(1) : e;
            if (std::ranges::all_of(ending, [](unsigned char c) { return std::isalnum(c) || c == '-' || c == '_' || c == '.'; }) && !ending.empty()) choice->endings.emplace_back(std::format("*.{}", ending), ending);
        }
        for (const auto& [name, pattern] : choice->endings) choice->filters.push_back({name.c_str(), pattern.c_str()});
        const auto properties = SDL_CreateProperties();
        if (const auto w = windows_.find(p.display); w != windows_.end()) SDL_SetPointerProperty(properties, SDL_PROP_FILE_DIALOG_WINDOW_POINTER, w->second.window.get());
        if (!choice->filters.empty()) {
            SDL_SetPointerProperty(properties, SDL_PROP_FILE_DIALOG_FILTERS_POINTER, choice->filters.data());
            SDL_SetNumberProperty(properties, SDL_PROP_FILE_DIALOG_NFILTERS_NUMBER, static_cast<Sint64>(choice->filters.size()));
        }
        if (!choice->title.empty()) SDL_SetStringProperty(properties, SDL_PROP_FILE_DIALOG_TITLE_STRING, choice->title.c_str());
        // A name without a place: the chooser begins where it would.
        if (p.what == What::save && !p.name.empty()) SDL_SetStringProperty(properties, SDL_PROP_FILE_DIALOG_LOCATION_STRING, choice->name.c_str());
        SDL_SetBooleanProperty(properties, SDL_PROP_FILE_DIALOG_MANY_BOOLEAN, p.what == What::files);
        const auto type = p.what == What::save ? SDL_FILEDIALOG_SAVEFILE : p.what == What::directory ? SDL_FILEDIALOG_OPENFOLDER : SDL_FILEDIALOG_OPENFILE;
        choosing_.push_back(std::move(choice));
        SDL_ShowFileDialogWithProperties(type, &Windows::chose, choosing_.back().get(), properties);
        SDL_DestroyProperties(properties);
    }
    // From any thread.
    static void SDLCALL chose(void* of, const char* const* files, int) {
        auto& choice = *static_cast<Choice*>(of);
        for (; files && *files; ++files) choice.files.emplace_back(std::u8string(reinterpret_cast<const char8_t*>(*files)));
        auto& self = *choice.self;
        {
            const std::lock_guard held{self.chosen_mutex_};
            self.chosen_.push_back(&choice);
        }
        self.wake();
    }
    void chosen() {
        std::vector<Choice*> done;
        {
            const std::lock_guard held{chosen_mutex_};
            done.swap(chosen_);
        }
        for (const auto* choice : done) {
            say_files(*talk_, choice->number, choice->files, choice->what == What::save);
            std::erase_if(choosing_, [&](const auto& c) { return c.get() == choice; });
        }
    }

    void looks() {
        const auto theme = SDL_GetSystemTheme();
        talk_->say(Looks{.dark = theme == SDL_SYSTEM_THEME_DARK ? Known::yes : theme == SDL_SYSTEM_THEME_LIGHT ? Known::no : Known::unknown});
    }

    // ── what happens ────────────────────────────────────────────────

    // Called while SDL holds the thread, for as long as a person sizes or moves a window: the size is told and frames are shown.
    static bool SDLCALL watched(void* of, SDL_Event* e) {
        auto& self = *static_cast<Windows*>(of);
        if (e->type < SDL_EVENT_WINDOW_FIRST || e->type > SDL_EVENT_WINDOW_LAST || !SDL_IsMainThread()) return true;
        if (e->type != SDL_EVENT_WINDOW_EXPOSED && e->type != SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) return true;
        if (auto* const w = self.window_of(e->window.windowID)) {
            self.sized(*w);
            self.talk_->serve();
        }
        return true;
    }

    Window* window_of(SDL_WindowID id) {
        auto* const window = SDL_GetWindowFromID(id);
        const auto  at     = window ? windows_.find(static_cast<std::uint32_t>(SDL_GetNumberProperty(SDL_GetWindowProperties(window), "openhal.display", 0))) : windows_.end();
        return at == windows_.end() ? nullptr : &at->second;
    }
    static std::uint64_t when(Uint64 ticks) { return now() - std::min<std::uint64_t>(SDL_GetTicksNS() - ticks, 1'000'000'000); }

    // A place in a window's units, across it from 0 to 32767. While a button is held the pointer goes on being told of by
    // the window that holds it, so the place may be outside that one (openhal §6.11).
    static std::pair<std::int32_t, std::int32_t> place(const Window& w, float x, float y, bool held = false) {
        int width = 1, height = 1;
        SDL_GetWindowSize(w.window.get(), &width, &height);
        const auto across = [held](float v, int size) {
            const auto at = std::lround(v * float(input::kAxisMost) / static_cast<float>(std::max(size - 1, 1)));
            return static_cast<std::int32_t>(held ? at : std::clamp(at, 0l, long{input::kAxisMost}));
        };
        return {across(x, width), across(y, height)};
    }
    static std::vector<Event> at(std::pair<std::int32_t, std::int32_t> where) {
        return {{ev::abs, ev::abs_x, where.first}, {ev::abs, ev::abs_y, where.second}};
    }

    void show_pointer(const Window& w) {
        if (!w.cursor) return void(SDL_HideCursor());
        SDL_SetCursor(w.cursor);
        SDL_ShowCursor();
    }
    Window* comes_over(SDL_WindowID id, std::uint64_t at) {
        auto* const w = window_of(id);
        if (w && under_ != w->id) {
            talk_->over(kPointer, under_ = w->id, at);
            show_pointer(*w);
        }
        return w;
    }

    void happens(const SDL_Event& e) {
        if (e.type == woken_event_) return void(woken_ = false);
        const auto time = when(e.common.timestamp);
        if (e.type >= SDL_EVENT_WINDOW_FIRST && e.type <= SDL_EVENT_WINDOW_LAST) return window(e.window, time);
        switch (e.type) {
            case SDL_EVENT_QUIT:    // a system that ends a program, and not one of its windows
                for (const auto& [id, w] : windows_)
                    if (!beside(w.as)) talk_->say(Asked{id});
                break;
            case SDL_EVENT_KEY_DOWN:
            case SDL_EVENT_KEY_UP:
                if (const auto code = evdev_of(e.key.scancode)) talk_->report(kKeyboard, time, std::array{Event{ev::key, code, e.key.repeat ? 2 : e.key.down ? 1 : 0}});
                break;
            case SDL_EVENT_TEXT_INPUT:
                if (const auto* w = window_of(e.text.windowID)) types(w->id, e.text.text);
                break;
            case SDL_EVENT_TEXT_EDITING:
                if (const auto* w = window_of(e.edit.windowID)) {
                    const std::string_view text = e.edit.text;
                    const auto             begin = byte_of(text, std::max(e.edit.start, 0));
                    if (text.size() < 3500) talk_->say(Text{w->id, false, std::string(text), begin, begin + byte_of(text.substr(begin), std::max(e.edit.length, 0))});
                }
                break;
            case SDL_EVENT_KEYMAP_CHANGED: layout(); break;
            case SDL_EVENT_SYSTEM_THEME_CHANGED: looks(); break;
            case SDL_EVENT_CLIPBOARD_UPDATE:
                if (!e.clipboard.owner) clipboard();
                break;
            case SDL_EVENT_DROP_BEGIN:
            case SDL_EVENT_DROP_FILE:
            case SDL_EVENT_DROP_TEXT:
            case SDL_EVENT_DROP_POSITION:
            case SDL_EVENT_DROP_COMPLETE: drops(e.drop); break;
            case SDL_EVENT_MOUSE_MOTION:
                if (auto* const w = comes_over(e.motion.windowID, time)) {
                    if (!SDL_GetWindowRelativeMouseMode(w->window.get())) return talk_->report(kPointer, time, at(place(*w, e.motion.x, e.motion.y, e.motion.state != 0)));
                    w->rest_x += e.motion.xrel, w->rest_y += e.motion.yrel;
                    std::vector<Event> events;
                    for (auto [rest, code] : {std::pair{&w->rest_x, ev::rel_x}, std::pair{&w->rest_y, ev::rel_y}})
                        if (const auto whole = static_cast<std::int32_t>(*rest)) events.push_back({ev::rel, code, whole}), *rest -= static_cast<float>(whole);
                    talk_->report(kPointer, time, events);
                }
                break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
            case SDL_EVENT_MOUSE_BUTTON_UP:
                if (auto* const w = comes_over(e.button.windowID, time)) {
                    constexpr std::array<std::uint16_t, 6> kButtons{0, ev::left, ev::middle, ev::right, ev::side, ev::extra};
                    const auto code = e.button.button < kButtons.size() ? kButtons[e.button.button] : std::uint16_t{0};
                    if (e.button.down) presses(*w);
                    auto events = SDL_GetWindowRelativeMouseMode(w->window.get()) ? std::vector<Event>{} : at(place(*w, e.button.x, e.button.y, true));   // a release may be outside
                    if (code) events.push_back({ev::key, code, e.button.down ? 1 : 0});
                    talk_->report(kPointer, time, events);
                }
                break;
            case SDL_EVENT_MOUSE_WHEEL:
                if (comes_over(e.wheel.windowID, time)) {
                    const auto turns = [&](float v) { return static_cast<std::int32_t>(std::lround(v * 120)); };
                    std::vector<Event> events;
                    if (e.wheel.y != 0) events.push_back({ev::rel, ev::rel_wheel_hi, turns(e.wheel.y)});
                    if (e.wheel.x != 0) events.push_back({ev::rel, ev::rel_hwheel_hi, turns(e.wheel.x)});
                    talk_->report(kPointer, time, events);
                }
                break;
            case SDL_EVENT_FINGER_DOWN:
            case SDL_EVENT_FINGER_MOTION:
            case SDL_EVENT_FINGER_UP:
            case SDL_EVENT_FINGER_CANCELED: touches(e.tfinger, time); break;
            case SDL_EVENT_PEN_PROXIMITY_IN:
            case SDL_EVENT_PEN_PROXIMITY_OUT:
            case SDL_EVENT_PEN_DOWN:
            case SDL_EVENT_PEN_UP:
            case SDL_EVENT_PEN_MOTION:
            case SDL_EVENT_PEN_BUTTON_DOWN:
            case SDL_EVENT_PEN_BUTTON_UP:
            case SDL_EVENT_PEN_AXIS: pen(e, time); break;
            case SDL_EVENT_GAMEPAD_ADDED: gamepad_comes(e.gdevice.which); break;
            case SDL_EVENT_GAMEPAD_REMOVED: gamepad_goes(e.gdevice.which); break;
            case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
            case SDL_EVENT_GAMEPAD_BUTTON_UP: gamepad_button(e.gbutton, time); break;
            case SDL_EVENT_GAMEPAD_AXIS_MOTION: gamepad_axis(e.gaxis, time); break;
            case SDL_EVENT_RENDER_TARGETS_RESET:
            case SDL_EVENT_RENDER_DEVICE_RESET:    // what the card held is lost
                for (auto& [id, w] : windows_) redraw(w);
                break;
            default: break;
        }
    }

    void window(const SDL_WindowEvent& e, std::uint64_t time) {
        auto* const w = window_of(e.windowID);
        if (!w) return;
        switch (e.type) {
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED: return talk_->say(Asked{w->id});
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
            case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
            case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
                sized(*w);
                return draw(*w);
            case SDL_EVENT_WINDOW_EXPOSED:
                stands(*w);
                return draw(*w);
            case SDL_EVENT_WINDOW_MOUSE_ENTER: return void(comes_over(e.windowID, time));
            case SDL_EVENT_WINDOW_MOUSE_LEAVE:
                if (under_ == w->id) talk_->over(kPointer, under_ = 0, time);
                return;
            case SDL_EVENT_WINDOW_FOCUS_LOST:
                talk_->let_go(kKeyboard, time);
                left_ = true;
                [[fallthrough]];
            default: return stands(*w);
        }
    }

    void presses(const Window& w) {
        std::set<std::uint32_t> stays;
        for (auto id = w.id; id != 0;) {
            stays.insert(id);
            const auto at = windows_.find(id);
            id = at == windows_.end() ? 0 : at->second.of;
        }
        dismiss(std::move(stays), "a person pressed elsewhere");
    }

    void redraw(Window& w) {
        if (!w.last) return;
        auto       picture   = *w.last;
        const auto waits     = w.waits;
        const auto presented = w.presented;    // whose answer is not this one's
        w.texture.reset(), w.holds = false;
        const Rect all{0, 0, static_cast<std::int32_t>(picture.width), static_cast<std::int32_t>(picture.height)};
        frame(w.id, waits.value_or(0), std::move(picture), {all});
        if (!waits) w.waits.reset(), w.presented = presented;
    }

    // Text of any length, in messages; cut between characters.
    void types(std::uint32_t display, std::string_view text) {
        while (!text.empty()) {
            auto part = std::min<std::size_t>(text.size(), 3500);
            while (part < text.size() && (static_cast<unsigned char>(text[part]) & 0xc0) == 0x80) --part;
            talk_->say(Text{display, true, std::string(text.substr(0, part)), 0, 0});
            text.remove_prefix(part);
        }
    }

    // What is printed on the keys, in the four levels of §6.12.
    void layout() {
        input::Layout all{.name = "this system's"};
        const SDL_Keymod levels[] = {SDL_KMOD_NONE, SDL_KMOD_SHIFT, SDL_KMOD_MODE, SDL_KMOD_SHIFT | SDL_KMOD_MODE};
        for (int s = SDL_SCANCODE_A; s <= SDL_SCANCODE_KP_PERIOD + 1; ++s) {
            const auto code = evdev_of(static_cast<SDL_Scancode>(s));
            SDL_Keycode plain = 0;
            for (std::uint16_t level = 0; code != 0 && level < std::size(levels); ++level) {
                const auto key = SDL_GetKeyFromScancode(static_cast<SDL_Scancode>(s), levels[level], false);
                if (level == 0) plain = key;
                // A key that is no character; a level that is as the plain one, where the system has no other there.
                if (key < 0x20 || key == 0x7f || key >= SDLK_EXTENDED_MASK || (level >= 2 && key == plain)) continue;
                all.keys.push_back(Event{code, level, static_cast<std::int32_t>(key)}.packed());
            }
        }
        for (std::span<const std::uint64_t> left{all.keys}; !left.empty();) {
            const auto part = left.first(std::min<std::size_t>(left.size(), 400));    // what one message holds
            talk_->say(input::Layout{all.name, std::exchange(all.first, false), {part.begin(), part.end()}});
            left = left.subspan(part.size());
        }
    }

    // ── touches, pens and gamepads ──────────────────────────────────

    void touches(const SDL_TouchFingerEvent& f, std::uint64_t time) {
        auto* const w = window_of(f.windowID);
        if (!w || SDL_GetTouchDeviceType(f.touchID) != SDL_TOUCH_DEVICE_DIRECT) return;    // a touch pad is a pointer
        if (!std::exchange(touch_there_, true))
            talk_->there(kTouch, {.kind = openhal::Kind::Input, .id = "touch", .name = "the touch screen of this system"},
                         Capabilities{.device = kTouch, .kinds = input::kind::touch,
                                      .axes = {ev::abs_slot, 0, kFingers - 1, ev::abs_touch_x, 0, input::kAxisMost, ev::abs_touch_y, 0, input::kAxisMost, ev::abs_tracking, 0, 65535,
                                               ev::abs_touch_pressure, 0, kPressure}});
        const auto down  = f.type == SDL_EVENT_FINGER_DOWN, up = f.type == SDL_EVENT_FINGER_UP || f.type == SDL_EVENT_FINGER_CANCELED;
        const auto none  = std::ranges::none_of(fingers_, [](const auto& finger) { return finger.has_value(); });
        auto       slot  = std::ranges::find(fingers_, std::optional(f.fingerID));
        if (slot == fingers_.end() && down) slot = std::ranges::find(fingers_, std::optional<SDL_FingerID>{});
        if (slot == fingers_.end()) return;
        if (none) talk_->over(kTouch, w->id, time);
        if (down) presses(*w);
        const auto across = [](float v) { return static_cast<std::int32_t>(std::clamp(v, 0.f, 1.f) * float(input::kAxisMost)); };
        std::vector<Event> events{{ev::abs, ev::abs_slot, static_cast<std::int32_t>(slot - fingers_.begin())}};
        if (down) *slot = f.fingerID, events.push_back({ev::abs, ev::abs_tracking, tracked_ = (tracked_ + 1) & 0xffff});
        if (up) slot->reset(), events.push_back({ev::abs, ev::abs_tracking, -1});
        else {
            events.append_range(std::array{Event{ev::abs, ev::abs_touch_x, across(f.x)}, Event{ev::abs, ev::abs_touch_y, across(f.y)},
                                           Event{ev::abs, ev::abs_touch_pressure, static_cast<std::int32_t>(std::clamp(f.pressure, 0.f, 1.f) * float(kPressure))}});
        }
        if (down && none) events.push_back({ev::key, ev::touch, 1});
        if (up && std::ranges::none_of(fingers_, [](const auto& finger) { return finger.has_value(); })) events.push_back({ev::key, ev::touch, 0});
        talk_->report(kTouch, time, events);
    }

    void pen(const SDL_Event& e, std::uint64_t time) {
        auto* const w = window_of(e.pproximity.windowID);    // where each event of a pen has it
        if (!std::exchange(pen_there_, true))
            talk_->there(kPen, {.kind = openhal::Kind::Input, .id = "pen", .name = "the pen of this system"},
                         Capabilities{.device = kPen, .kinds = input::kind::pen,
                                      .axes = {ev::abs_x, 0, input::kAxisMost, ev::abs_y, 0, input::kAxisMost, ev::abs_pressure, 0, kPressure, ev::abs_tilt_x, ~std::uint32_t{89}, 90, ev::abs_tilt_y, ~std::uint32_t{89}, 90}});
        if (e.type == SDL_EVENT_PEN_PROXIMITY_OUT) {
            talk_->let_go(kPen, time);
            return talk_->over(kPen, 0, time);
        }
        if (!w) return;
        talk_->over(kPen, w->id, time);
        std::vector<Event> events;
        const auto         tool = [&](bool eraser, bool is) { events.push_back({ev::key, eraser ? ev::eraser : ev::pen, is}); };
        switch (e.type) {
            case SDL_EVENT_PEN_DOWN:
                presses(*w);
                tool(e.ptouch.eraser, true);
                events.append_range(at(place(*w, e.ptouch.x, e.ptouch.y)));
                events.push_back({ev::key, ev::touch, 1});
                break;
            case SDL_EVENT_PEN_UP: events = {{ev::key, ev::touch, 0}}; break;
            case SDL_EVENT_PEN_MOTION: events = at(place(*w, e.pmotion.x, e.pmotion.y)); break;
            case SDL_EVENT_PEN_BUTTON_DOWN:
            case SDL_EVENT_PEN_BUTTON_UP:
                if (e.pbutton.button <= 2) events = {{ev::key, e.pbutton.button == 1 ? ev::stylus : ev::stylus2, e.pbutton.down ? 1 : 0}};
                break;
            case SDL_EVENT_PEN_AXIS:
                if (e.paxis.axis == SDL_PEN_AXIS_PRESSURE) events = {{ev::abs, ev::abs_pressure, static_cast<std::int32_t>(e.paxis.value * float(kPressure))}};
                if (e.paxis.axis == SDL_PEN_AXIS_XTILT) events = {{ev::abs, ev::abs_tilt_x, static_cast<std::int32_t>(e.paxis.value)}};
                if (e.paxis.axis == SDL_PEN_AXIS_YTILT) events = {{ev::abs, ev::abs_tilt_y, static_cast<std::int32_t>(e.paxis.value)}};
                break;
            default: tool(false, true);
        }
        talk_->report(kPen, time, events);
    }

    // What tells of them takes longer to begin than a window to open, so it begins a second after the rest, or when somebody listens.
    void gamepads_there() {
        gamepads_due_.reset();
        if (std::exchange(gamepads_there_, true)) return;
        if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) return void(gamepads_there_ = false);    // there are none, then
        int count = 0;
        const std::unique_ptr<SDL_JoystickID, Freed> all{SDL_GetGamepads(&count)};
        for (int i = 0; i < count; ++i) gamepad_comes(all.get()[i]);
    }
    void does(const input::Listens& l) {
        gamepads_heard_ = (l.kinds & input::kind::gamepad) != 0;
        if (gamepads_heard_) gamepads_there();
        for (auto& g : gamepads_) gamepads_heard_ ? gamepad_opens(g) : g.closes();
    }
    // How its axes stand is said with it: who listens begins with that.
    void gamepad_opens(Gamepad& g) {
        if (g.pad || !(g.pad = SDL_OpenGamepad(g.which))) return;
        std::vector<Event> stand;
        for (std::size_t i = 0; i < kGamepadAxes.size(); ++i) stand.push_back({ev::abs, kGamepadAxes[i], SDL_GetGamepadAxis(g.pad, static_cast<SDL_GamepadAxis>(i))});
        talk_->report(g.id, now(), stand);
    }
    void gamepad_comes(SDL_JoystickID which) {
        if (std::ranges::contains(gamepads_, which, &Gamepad::which)) return;
        const auto  id   = next_gamepad_++;
        const auto* name = SDL_GetGamepadNameForID(which);
        const auto* path = SDL_GetGamepadPathForID(which);
        constexpr std::uint32_t kLeast = ~std::uint32_t{32767}, kMost = 32767;
        talk_->there(id, {.kind = openhal::Kind::Input, .id = std::format("gamepad-{}", path && *path ? path : std::to_string(which)), .name = name && *name ? name : "a gamepad"},
                     Capabilities{.device = id, .kinds = input::kind::gamepad,
                                  .axes = {ev::abs_x, kLeast, kMost, ev::abs_y, kLeast, kMost, ev::abs_rx, kLeast, kMost, ev::abs_ry, kLeast, kMost, ev::abs_z, 0, kMost, ev::abs_rz, 0, kMost,
                                           ev::abs_hat_x, ~std::uint32_t{0}, 1, ev::abs_hat_y, ~std::uint32_t{0}, 1}});
        auto& g = gamepads_.emplace_back(which, nullptr, id);
        if (gamepads_heard_) gamepad_opens(g);
    }
    void gamepad_goes(SDL_JoystickID which) {
        const auto at = std::ranges::find(gamepads_, which, &Gamepad::which);
        if (at == gamepads_.end()) return;
        talk_->let_go(at->id, now());
        talk_->say(Gone{at->id, "it was taken away"});
        gamepads_.erase(at);
    }
    void gamepad_button(const SDL_GamepadButtonEvent& e, std::uint64_t time) {
        const auto at = std::ranges::find(gamepads_, e.which, &Gamepad::which);
        if (at == gamepads_.end() || !at->pad || e.button >= kGamepadButtons.size()) return;
        const auto held = [&](SDL_GamepadButton b) { return SDL_GetGamepadButton(at->pad, b) ? 1 : 0; };
        std::vector<Event> events;
        if (const auto code = kGamepadButtons[e.button]) events.push_back({ev::key, code, e.down ? 1 : 0});
        else if (e.button >= SDL_GAMEPAD_BUTTON_DPAD_UP && e.button <= SDL_GAMEPAD_BUTTON_DPAD_RIGHT) {
            const auto x = held(SDL_GAMEPAD_BUTTON_DPAD_RIGHT) - held(SDL_GAMEPAD_BUTTON_DPAD_LEFT), y = held(SDL_GAMEPAD_BUTTON_DPAD_DOWN) - held(SDL_GAMEPAD_BUTTON_DPAD_UP);
            if (std::exchange(at->cross_x, x) != x) events.push_back({ev::abs, ev::abs_hat_x, x});
            if (std::exchange(at->cross_y, y) != y) events.push_back({ev::abs, ev::abs_hat_y, y});
        }
        talk_->report(at->id, time, events);
    }
    void gamepad_axis(const SDL_GamepadAxisEvent& e, std::uint64_t time) {
        const auto at = std::ranges::find(gamepads_, e.which, &Gamepad::which);
        if (at != gamepads_.end() && e.axis < kGamepadAxes.size()) talk_->report(at->id, time, std::array{Event{ev::abs, kGamepadAxes[e.axis], e.value}});
    }
    void does(const input::Effect& e) {
        const auto at = std::ranges::find(gamepads_, e.device, &Gamepad::id);
        if (at != gamepads_.end() && at->pad) SDL_RumbleGamepad(at->pad, static_cast<Uint16>(std::min(e.strong, 65535u)), static_cast<Uint16>(std::min(e.weak, 65535u)), e.milliseconds);
    }

    inline static bool                                there_ { false };

    Talk*                                             talk_ { nullptr };
    bool                                              gamepads_there_ { false }, touch_there_ { false }, pen_there_ { false }, left_ { false };
    std::uint32_t                                     woken_event_ { 0 };
    std::atomic<bool>                                 woken_ { false };
    std::map<std::uint32_t, Window>                   windows_;
    std::vector<Window>                               dead_;
    Owned<SDL_Window>                                 waits_;                   // nobody's, and never shown: `wait`
    std::uint32_t                                     under_ { 0 };    // the pointer
    std::map<SDL_SystemCursor, Owned<SDL_Cursor>>     cursors_;
    std::uint64_t                                     numbers_ { 0 }, clipboard_ { 0 }, users_ { 0 }, dropping_ { 0 };
    std::vector<std::byte>                            given_;
    bool                                              only_text_ { false };    // of our user's
    std::map<std::uint64_t, Dropped>                  dropped_;
    std::vector<std::unique_ptr<Choice>>              choosing_;
    std::mutex                                        chosen_mutex_;
    std::vector<Choice*>                              chosen_;
    std::array<std::optional<SDL_FingerID>, kFingers> fingers_;
    std::int32_t                                      tracked_ { 0 };
    std::vector<Gamepad>                              gamepads_;
    bool                                              gamepads_heard_ { false };
    std::optional<std::uint64_t>                      gamepads_due_;    // when they are looked for
    std::uint32_t                                     next_gamepad_ { kFirstGamepad };
};

}  // namespace

Had windows() { return Windows::open(); }

}  // namespace openhal::display
