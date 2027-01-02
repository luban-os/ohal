// What is said to a compositor of Wayland, by a library of the case's own in the place of libwayland-client: one gives every picture back once it has
// read it, as they nearly all do, another keeps each until the next one comes, as it may, and a third keeps even those.
#ifdef __linux__
#include <cstdarg>
#include <sys/mman.h>
#endif
import std;
import mcpplibs.mtest;
import openhal.display.provider;
import openhal.display.wayland;
import openhal.link;

#ifdef __linux__
using namespace mcpplibs::mtest;
using namespace openhal;
using namespace openhal::display;

namespace {

// An object the library knows, and what a compositor has of it.
struct Thing {
    std::string                what;
    void (**told)() { nullptr };
    void*                      self { nullptr };
    const std::uint32_t*       pixels { nullptr };    // of a pool
    std::size_t                bytes { 0 };
    Thing*                     of { nullptr };        // a buffer's pool,
    std::int32_t               offset { 0 }, width { 0 }, height { 0 }, stride { 0 };    // and where in it
    std::uint32_t              format { 0 };
};
struct Interface { const char* name; int version, method_count; const void* methods; int event_count; const void* events; };
const Interface kRegistry{"wl_registry", 1, 0, nullptr, 0, nullptr}, kShm{"wl_shm", 1, 0, nullptr, 0, nullptr}, kPool{"wl_shm_pool", 1, 0, nullptr, 0, nullptr}, kBuffer{"wl_buffer", 1, 0, nullptr, 0, nullptr};

struct Server {
    std::vector<std::unique_ptr<Thing>> things;
    bool                                keeps { false }, hoards { false };
    int                                 pools { 0 }, buffers { 0 }, destroyed { 0 }, commits { 0 };
    Thing *                             attached { nullptr }, *shown { nullptr };
    std::vector<Rect>                   damage;
    std::int32_t                        width { 0 }, height { 0 };
    std::vector<std::uint32_t>          seen;    // as a person would: what was damaged is read anew, and nothing else

    Thing* make(std::string what) { return things.emplace_back(std::make_unique<Thing>(std::move(what))).get(); }
    void releases(Thing* buffer) { if (buffer && buffer->told) reinterpret_cast<void (*)(void*, void*)>(buffer->told[0])(buffer->self, buffer); }
    void commit() {
        ++commits;
        if (!attached) return;
        if (attached->width != width || attached->height != height) width = attached->width, height = attached->height, seen.assign(std::size_t(width) * std::size_t(height), 0x12345678u), damage = {{0, 0, width, height}};
        for (const auto& r : damage)
            for (auto y = std::max(r.y, 0); y < std::min(r.y + r.height, height); ++y)
                for (auto x = std::max(r.x, 0); x < std::min(r.x + r.width, width); ++x)
                    seen[std::size_t(y) * std::size_t(width) + std::size_t(x)] = attached->of->pixels[(std::size_t(attached->offset) + std::size_t(y) * std::size_t(attached->stride)) / 4 + std::size_t(x)];
        damage.clear();
        auto* const before = std::exchange(shown, std::exchange(attached, nullptr));
        if (hoards) hoard.insert(shown);
        else if (!keeps) came.push_back(shown);
        else if (before && before != shown) came.push_back(before);
    }
    std::vector<Thing*> came;    // events that wait until they are dispatched
    std::set<Thing*>    hoard;   // and what is kept though another was given
    void returns() { came.append_range(std::exchange(hoard, {})); }
    void dispatches() { for (auto* const buffer : std::exchange(came, {})) releases(buffer); }
};
Server* server = nullptr;

void* create_queue(void*) { return server->make("queue"); }
void  destroy_queue(void*) {}
void* wrap(void* of) { return of; }
void  unwrap(void*) {}
void  set_queue(void*, void*) {}
int   flush(void*) { return 0; }
int   roundtrip(void*, void*) {
    for (std::size_t i = 0; i < server->things.size(); ++i)
        if (auto& t = *server->things[i]; t.what == "wl_registry" && t.told) reinterpret_cast<void (*)(void*, void*, std::uint32_t, const char*, std::uint32_t)>(t.told[0])(t.self, &t, 4, "wl_shm", 1);
    return 1;
}
int           listens(void* proxy, void (**told)(), void* self) { return static_cast<Thing*>(proxy)->told = told, static_cast<Thing*>(proxy)->self = self, 0; }
void          destroys(void* proxy) { static_cast<Thing*>(proxy)->told = nullptr, server->destroyed += static_cast<Thing*>(proxy)->what == "wl_buffer"; }
std::uint32_t version(void*) { return 4; }
void*         makes(void* of, std::uint32_t, const Interface* interface, ...) {
    auto* const made = server->make(interface->name);
    va_list     all;
    va_start(all, interface);
    va_arg(all, void*);
    if (interface == &kPool) {
        const int file = va_arg(all, int);
        made->bytes = static_cast<std::size_t>(va_arg(all, std::int32_t)), ++server->pools;
        made->pixels = static_cast<const std::uint32_t*>(::mmap(nullptr, made->bytes, PROT_READ, MAP_SHARED, file, 0));
    } else if (interface == &kBuffer) {
        ++server->buffers;
        made->of = static_cast<Thing*>(of), made->offset = va_arg(all, std::int32_t), made->width = va_arg(all, std::int32_t), made->height = va_arg(all, std::int32_t), made->stride = va_arg(all, std::int32_t), made->format = va_arg(all, std::uint32_t);
        if (std::size_t(made->offset) + std::size_t(made->stride) * std::size_t(made->height) > made->of->bytes) made->what = "a buffer beyond its memory";
    }
    va_end(all);
    return made;
}
void* binds(void*, std::uint32_t, const Interface* interface, std::uint32_t, ...) { return server->make(interface->name); }
void  says(void* proxy, std::uint32_t what, ...) {
    if (static_cast<Thing*>(proxy)->what != "surface") return;
    va_list all;
    va_start(all, what);
    if (what == 1) server->attached = va_arg(all, Thing*);
    if (what == 9) { Rect r; r.x = va_arg(all, std::int32_t), r.y = va_arg(all, std::int32_t), r.width = va_arg(all, std::int32_t), r.height = va_arg(all, std::int32_t); server->damage.push_back(r); }
    if (what == 6) server->commit();
    va_end(all);
}
void* found(const char* name) {
    static const std::map<std::string_view, void*> all{
        {"wl_display_create_queue", reinterpret_cast<void*>(&create_queue)}, {"wl_event_queue_destroy", reinterpret_cast<void*>(&destroy_queue)}, {"wl_proxy_create_wrapper", reinterpret_cast<void*>(&wrap)},
        {"wl_proxy_wrapper_destroy", reinterpret_cast<void*>(&unwrap)}, {"wl_proxy_set_queue", reinterpret_cast<void*>(&set_queue)}, {"wl_display_roundtrip_queue", reinterpret_cast<void*>(&roundtrip)},
        {"wl_display_flush", reinterpret_cast<void*>(&flush)}, {"wl_proxy_marshal", reinterpret_cast<void*>(&says)}, {"wl_proxy_marshal_constructor", reinterpret_cast<void*>(&makes)},
        {"wl_proxy_marshal_constructor_versioned", reinterpret_cast<void*>(&binds)}, {"wl_proxy_add_listener", reinterpret_cast<void*>(&listens)}, {"wl_proxy_destroy", reinterpret_cast<void*>(&destroys)},
        {"wl_proxy_get_version", reinterpret_cast<void*>(&version)}, {"wl_registry_interface", const_cast<Interface*>(&kRegistry)}, {"wl_shm_interface", const_cast<Interface*>(&kShm)},
        {"wl_shm_pool_interface", const_cast<Interface*>(&kPool)}, {"wl_buffer_interface", const_cast<Interface*>(&kBuffer)}};
    const auto at = all.find(name);
    return at == all.end() ? nullptr : at->second;
}

// A surface, a program's memory with room for two pictures, and who has them read.
struct Window {
    Server                        world;
    int                           read { 0 };
    std::unique_ptr<Compositor>   compositor;
    void*                         surface;
    std::shared_ptr<link::Shared> memory;
    static constexpr std::int32_t kWidth = 60, kHeight = 40;
    std::mt19937                  random{5};

    explicit Window(bool keeps) {
        server = &world, world.keeps = keeps;
        compositor = Compositor::upon(world.make("display"), &found, [this](void*) { ++read; });
        surface = world.make("surface");
        const auto unit = link::Shared::unit();
        memory = *link::Shared::make((std::uint64_t{kWidth} * kHeight * 8 + unit - 1) / unit * unit);
        for (auto& pixel : pixels(0)) pixel = random();
    }
    std::span<std::uint32_t> pixels(int place) { return {reinterpret_cast<std::uint32_t*>(memory->bytes().data()) + place * kWidth * kHeight, std::size_t(kWidth) * kHeight}; }
    Picture picture(int place, std::int32_t width = kWidth, std::int32_t height = kHeight) const {
        return {.memory = memory, .offset = std::uint64_t(place) * kWidth * kHeight * 4, .stride = kWidth * 4, .width = std::uint32_t(width), .height = std::uint32_t(height)};
    }
    Rect other(int place) {
        const Rect r{std::int32_t(random() % 40), std::int32_t(random() % 30), 1 + std::int32_t(random() % 20), 1 + std::int32_t(random() % 10)};
        for (auto y = r.y; y < r.y + r.height; ++y) for (auto x = r.x; x < r.x + r.width; ++x) pixels(place)[std::size_t(y * kWidth + x)] = random();
        return r;
    }
    bool shows(int place) { return std::ranges::equal(world.seen, pixels(place)); }
};
constexpr Rect          kAll{0, 0, Window::kWidth, Window::kHeight};
constexpr std::uint64_t kBy = 100;    // until when a picture is to be read

}  // namespace

UTest Wayland__APictureIsReadWhereItLies{"Wayland.APictureIsReadWhereItLies", tag{"display"}, clause{"HAL-DISPLAY-WINDOWS"}, [] {
    Window w(false);
    expect(fatal(w.compositor != nullptr));
    expect(w.compositor->puts(w.surface, w.picture(0), {&kAll, 1}, w.kWidth, w.kHeight, true, kBy) == Compositor::Way::read_there && w.shows(0) && w.read == 0);
    w.world.dispatches();
    expect(w.read == 1) << "it says so once it has read it";
    for (int i = 0; i < 50; ++i) {
        const auto changed = w.other(0);
        expect(w.compositor->puts(w.surface, w.picture(0), {&changed, 1}, w.kWidth, w.kHeight, true, kBy) == Compositor::Way::read_there && w.shows(0)) << i;
        w.world.dispatches();
    }
    expect(w.read == 51 && w.world.pools == 1 && w.world.buffers == 1) << "the memory is given once, and a frame is a few words" << w.world.pools << w.world.buffers;
    // One before the last was read lies elsewhere.
    const auto changed = w.other(0);
    expect(w.compositor->puts(w.surface, w.picture(0), {&changed, 1}, w.kWidth, w.kHeight, true, kBy) == Compositor::Way::read_there);
    std::ranges::copy(w.pixels(0), w.pixels(1).begin());
    const auto again = w.other(1);
    expect(w.compositor->puts(w.surface, w.picture(1), {&again, 1}, w.kWidth, w.kHeight, true, kBy) == Compositor::Way::read_there && w.shows(1));
    w.world.dispatches();
    expect(w.read == 53 && w.world.pools == 1 && w.world.buffers == 2);
}};

UTest Wayland__OneThatIsKeptIsShownFromACopy{"Wayland.OneThatIsKeptIsShownFromACopy", tag{"display"}, clause{"HAL-DISPLAY-WINDOWS"}, [] {
    Window w(true);
    expect(fatal(w.compositor != nullptr));
    expect(w.compositor->puts(w.surface, w.picture(0), {&kAll, 1}, w.kWidth, w.kHeight, true, kBy) == Compositor::Way::read_there);
    w.world.dispatches();
    w.compositor->looks(kBy - 1);
    w.world.dispatches();
    expect(w.read == 0 && w.compositor->due() == kBy) << "it has the program's memory still";
    w.compositor->looks(kBy);
    expect(w.shows(0) && w.read == 0);
    w.world.dispatches();
    expect(w.read == 1 && !w.compositor->due()) << "and not any more";
    // From now on the program's memory is its own as soon as a picture was given; what it writes there is not seen.
    for (int i = 0; i < 50; ++i) {
        const auto changed = w.other(0);
        const std::vector<std::uint32_t> drawn(w.pixels(0).begin(), w.pixels(0).end());
        expect(w.compositor->puts(w.surface, w.picture(0), {&changed, 1}, w.kWidth, w.kHeight, true, kBy) == Compositor::Way::copied) << i;
        expect(w.world.seen == drawn) << "picture" << i;
        if (i % 3) w.world.dispatches();
    }
    expect(w.read == 1 && w.world.buffers <= 5) << w.world.buffers;
    // It was only late: it gives back what it shows, and reads the program's memory again.
    w.world.dispatches(), w.world.keeps = false;
    const auto changed = w.other(0);
    expect(w.compositor->puts(w.surface, w.picture(0), {&changed, 1}, w.kWidth, w.kHeight, true, kBy) == Compositor::Way::copied && w.shows(0));
    w.world.dispatches();
    const auto again = w.other(0);
    expect(w.compositor->puts(w.surface, w.picture(0), {&again, 1}, w.kWidth, w.kHeight, true, kBy) == Compositor::Way::read_there && w.shows(0));
}};

UTest Wayland__OneThatIsNeverGivenBackIsNotWaitedForWithoutEnd{"Wayland.OneThatIsNeverGivenBackIsNotWaitedForWithoutEnd", tag{"display"}, clause{"HAL-DISPLAY-WINDOWS"}, [] {
    Window w(true);
    expect(fatal(w.compositor != nullptr));
    w.world.hoards = true;
    const auto another = [&] {
        const auto changed = w.other(0);
        const std::vector<std::uint32_t> drawn(w.pixels(0).begin(), w.pixels(0).end());
        const auto way = w.compositor->puts(w.surface, w.picture(0), {&changed, 1}, w.kWidth, w.kHeight, true, kBy);
        return way == Compositor::Way::copied && w.world.seen == drawn;
    };
    expect(w.compositor->puts(w.surface, w.picture(0), {&kAll, 1}, w.kWidth, w.kHeight, true, kBy) == Compositor::Way::read_there);
    w.compositor->looks(kBy), w.world.dispatches();
    expect(w.read == 0 && w.shows(0) && w.compositor->due() == kBy + Compositor::kPatience) << "a copy takes its place, and it is waited for a while more";
    w.compositor->looks(kBy + Compositor::kPatience - 1);
    expect(w.read == 0);
    w.compositor->looks(kBy + Compositor::kPatience);
    expect(w.read == 1 && !w.compositor->due()) << "the program goes on";
    for (int i = 0; i < 20; ++i) expect(another()) << i;
    expect(w.world.buffers <= 5) << "nor is there a copy more for each picture" << w.world.buffers;
    // It gives everything back in the end, and nobody is told of the first one twice.
    w.world.hoards = false, w.world.keeps = false;
    w.world.returns(), w.world.dispatches();
    expect(w.read == 1);
    const auto changed = w.other(0);
    expect(w.compositor->puts(w.surface, w.picture(0), {&changed, 1}, w.kWidth, w.kHeight, true, kBy) == Compositor::Way::read_there && w.shows(0));
    w.world.dispatches();
    expect(w.read == 2);
}};

UTest Wayland__WhatIsSaidBesideAPictureCounts{"Wayland.WhatIsSaidBesideAPictureCounts", tag{"display"}, clause{"HAL-DISPLAY-WINDOWS"}, [] {
    Window w(false);
    expect(fatal(w.compositor != nullptr));
    expect(w.compositor->puts(w.surface, w.picture(0), {&kAll, 1}, w.kWidth, w.kHeight, true, kBy) == Compositor::Way::read_there);
    w.world.dispatches();
    // The program draws the next one already: the surface is committed, and none of it is read.
    const std::vector<std::uint32_t> drawn(w.pixels(0).begin(), w.pixels(0).end());
    for (auto& pixel : w.pixels(0)) pixel = w.random();
    const auto commits = w.world.commits;
    w.compositor->stays(w.surface);
    w.world.dispatches();
    expect(w.world.commits == commits + 1 && w.world.seen == drawn && w.read == 1);
}};

UTest Wayland__AWindowGoesWhileItsPictureIsRead{"Wayland.AWindowGoesWhileItsPictureIsRead", tag{"display"}, clause{"HAL-DISPLAY-WINDOWS"}, [] {
    for (const bool keeps : {false, true}) {
        Window w(keeps);
        expect(fatal(w.compositor != nullptr));
        expect(w.compositor->puts(w.surface, w.picture(0), {&kAll, 1}, w.kWidth, w.kHeight, true, kBy) == Compositor::Way::read_there);
        if (keeps) w.compositor->looks(kBy);
        // The compositor lets it go after the window has: nobody is told of a surface that is no more, and its memory goes after its name.
        w.compositor->gone(w.surface);
        w.world.dispatches();
        expect(w.read == 0 && w.world.destroyed == w.world.buffers) << w.world.destroyed << w.world.buffers;
        // Another window has the same memory.
        w.surface = w.world.make("surface");
        expect(w.compositor->puts(w.surface, w.picture(0), {&kAll, 1}, w.kWidth, w.kHeight, true, kBy) == Compositor::Way::read_there && w.shows(0) && w.world.pools <= 2);
        w.compositor.reset();
        w.world.dispatches();
        expect(w.read == 0);
    }
}};

UTest Wayland__APictureOfAnotherSizeIsNotStretched{"Wayland.APictureOfAnotherSizeIsNotStretched", tag{"display"}, clause{"HAL-DISPLAY-WINDOWS"}, [] {
    for (const bool opaque : {true, false}) {
        Window w(false);
        expect(fatal(w.compositor != nullptr));
        // The window is larger than its picture, and then smaller.
        for (const auto& [width, height] : {std::pair{w.kWidth + 30, w.kHeight + 10}, std::pair{w.kWidth - 20, w.kHeight - 10}}) {
            expect(w.compositor->puts(w.surface, w.picture(0), {&kAll, 1}, width, height, opaque, kBy) == Compositor::Way::copied);
            bool same = w.world.width == width && w.world.height == height;
            for (std::int32_t y = 0; same && y < height; ++y)
                for (std::int32_t x = 0; same && x < width; ++x)
                    same = w.world.seen[std::size_t(y * width + x)] == (x < w.kWidth && y < w.kHeight ? w.pixels(0)[std::size_t(y * w.kWidth + x)] : opaque ? 0xff000000u : 0u);
            expect(same) << width << height << opaque;
            w.world.dispatches();
        }
        expect(w.read == 0);
        // Of its size again, it is read where it lies.
        expect(w.compositor->puts(w.surface, w.picture(0), {&kAll, 1}, w.kWidth, w.kHeight, opaque, kBy) == Compositor::Way::read_there && w.shows(0));
    }
}};
#endif
