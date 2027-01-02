// openhal.display.wayland, on Linux; elsewhere there is no such compositor.
module;
#ifdef __linux__
#include <fcntl.h>
#include <sys/stat.h>
#endif

module openhal.display.wayland;

import std;
import openkal.stream;
import openkal.types;

namespace openhal::display {

#ifdef __linux__

namespace {

// The little of libwayland-client that is used, as it has it for good.
struct Proxy;
struct Interface { const char* name; int version, method_count; const void* methods; int event_count; const void* events; };
enum : std::uint32_t {
    display_get_registry = 1, registry_bind = 0, shm_create_pool = 0, pool_create_buffer = 0, pool_destroy = 1, buffer_destroy = 0,
    surface_attach = 1, surface_damage = 2, surface_commit = 6, surface_damage_buffer = 9,
};
constexpr std::uint32_t kArgb = 0, kXrgb = 1;    // wl_shm's numbers of the two every compositor takes

}  // namespace

struct Compositor::State {
    void*                            display { nullptr };
    Proxy*                           shm { nullptr };
    std::function<void(void*)>       read;
    const Interface *registry_interface { nullptr }, *shm_interface { nullptr }, *pool_interface { nullptr }, *buffer_interface { nullptr };

    void* (*create_queue)(void*) { nullptr };
    void (*destroy_queue)(void*) { nullptr };
    void* (*wrap)(void*) { nullptr };
    void (*unwrap)(void*) { nullptr };
    void (*set_queue)(Proxy*, void*) { nullptr };
    int (*roundtrip)(void*, void*) { nullptr };
    int (*flush)(void*) { nullptr };
    void (*says)(Proxy*, std::uint32_t, ...) { nullptr };
    Proxy* (*makes)(Proxy*, std::uint32_t, const Interface*, ...) { nullptr };
    Proxy* (*binds)(Proxy*, std::uint32_t, const Interface*, std::uint32_t, ...) { nullptr };
    int (*listens)(Proxy*, void (**)(), void*) { nullptr };
    void (*destroys)(Proxy*) { nullptr };
    std::uint32_t (*version)(Proxy*) { nullptr };

    // A picture as the compositor knows it: where it lies in which memory. `busy`: the compositor has it still.
    struct Buffer {
        State*                      all { nullptr };
        void*                       surface { nullptr };
        Proxy*                      proxy { nullptr };
        std::weak_ptr<link::Shared> of;             // a program's;
        std::shared_ptr<link::Shared> own;          // or ours
        std::uint64_t               offset { 0 };
        std::uint32_t               stride { 0 };
        std::int32_t                width { 0 }, height { 0 };
        bool                        opaque { true }, busy { false }, waited { false };    // `waited`: `read` is told of it
        std::optional<std::vector<Rect>> lacks;     // of ours: what changed since it was drawn; nothing: all of it
        ~Buffer() { if (proxy) all->says(proxy, buffer_destroy), all->destroys(proxy); }
    };
    struct Surface {
        std::vector<std::unique_ptr<Buffer>> programs, ours;
        bool                                 keeps { false };    // the compositor has a picture until the next one comes,
        const Buffer*                        last { nullptr };   // which is this one
        std::tuple<std::int32_t, std::int32_t, bool> is;         // how large it is, and whether nothing is seen through it
        std::optional<Picture>               picture;            // of the program's, and until when it is to be read
        std::uint64_t                        by { 0 };           // (0: it was)
        bool                                 replaced { false };
    };
    std::map<void*, Surface> surfaces;
    // The compositor's own of each memory, for as long as somebody here has the memory; none where it cannot be given.
    struct Pool { std::weak_ptr<link::Shared> of; Proxy* proxy { nullptr }; };
    std::map<const link::Shared*, Pool> pools;

    ~State() {
        surfaces.clear();
        for (const auto& [memory, pool] : pools) lets_go(pool.proxy);
        if (shm) destroys(shm);
    }
    void lets_go(Proxy* pool) { if (pool) says(pool, pool_destroy), destroys(pool); }

    // openkal-linux's stream is the descriptor.
    static int descriptor(const link::Shared& memory) { return static_cast<int>(kal_stream_of(kal_handle{kal::kind::file, memory.file().file()}).h); }
    Proxy* pool(const std::shared_ptr<link::Shared>& memory) {
        std::erase_if(pools, [&](const auto& each) { return each.second.of.expired() && (lets_go(each.second.proxy), true); });
        const auto [at, is_new] = pools.try_emplace(memory.get());
        if (!is_new) return at->second.proxy;
        at->second.of = memory;
        // Who made the memory may not make it shorter from now on, where it can be held to that. A compositor guards itself besides, and ends who did it.
        ::fcntl(descriptor(*memory), F_ADD_SEALS, F_SEAL_SHRINK);
        struct stat is {};
        if (::fstat(descriptor(*memory), &is) != 0 || is.st_size <= 0 || is.st_size > std::numeric_limits<std::int32_t>::max()) return nullptr;
        return at->second.proxy = makes(shm, shm_create_pool, pool_interface, nullptr, descriptor(*memory), static_cast<std::int32_t>(is.st_size));
    }
    std::unique_ptr<Buffer> buffer(void* surface, const std::shared_ptr<link::Shared>& memory, std::uint64_t offset, std::uint32_t stride, std::int32_t width, std::int32_t height, bool opaque) {
        auto* const from = pool(memory);
        if (!from) return nullptr;
        auto made = std::make_unique<Buffer>();
        made->all = this, made->surface = surface, made->of = memory, made->offset = offset, made->stride = stride, made->width = width, made->height = height, made->opaque = opaque;
        made->proxy = makes(from, pool_create_buffer, buffer_interface, nullptr, static_cast<std::int32_t>(offset), width, height, static_cast<std::int32_t>(stride), opaque ? kXrgb : kArgb);
        if (!made->proxy) return nullptr;
        static void (*released[])() = {reinterpret_cast<void (*)()>(+[](void* self, Proxy*) {
            auto& b = *static_cast<Buffer*>(self);
            if (!std::exchange(b.busy, false)) return;
            if (!b.own) return b.all->has_read(b);
            // It gave back what it shows, before there was another: it was late once, and keeps nothing.
            if (const auto on = b.all->surfaces.find(b.surface); on != b.all->surfaces.end() && on->second.last == &b) on->second.keeps = false;
        })};
        listens(made->proxy, released, made.get());
        return made;
    }
    void has_read(Buffer& b) {
        if (!std::exchange(b.waited, false)) return;
        if (auto& on = surfaces.at(b.surface); std::ranges::none_of(on.programs, [](const auto& each) { return each->waited; })) on.by = 0, on.picture.reset();
        read(b.surface);
    }
    void shows(void* surface, Buffer& buffer, std::span<const Rect> changed) {
        auto* const to = static_cast<Proxy*>(surface);
        auto&       on = surfaces[surface];
        // What changed is other than in the picture before; of a surface that is another now, that is all of it.
        const Rect all{0, 0, buffer.width, buffer.height};
        const std::tuple is{buffer.width, buffer.height, buffer.opaque};
        if (!on.last || on.is != is) changed = {&all, 1};
        on.is = is;
        says(to, surface_attach, buffer.proxy, 0, 0);
        // Older surfaces are told in units of their own: all of it, then.
        if (version(to) >= surface_damage_buffer_since) for (const auto& r : changed) says(to, surface_damage_buffer, r.x, r.y, r.width, r.height);
        else says(to, surface_damage, 0, 0, std::numeric_limits<std::int32_t>::max(), std::numeric_limits<std::int32_t>::max());
        says(to, surface_commit);
        buffer.busy = true, on.last = &buffer;
        flush(display);
    }
    static constexpr std::uint32_t surface_damage_buffer_since = 4;
    Way copies(void* surface, const Picture& picture, std::span<const Rect> changed, std::int32_t width, std::int32_t height, bool opaque);
};

std::unique_ptr<Compositor> Compositor::upon(void* display, const Found& found, std::function<void(void*)> read) {
    auto       s    = std::make_unique<State>();
    bool       all  = display != nullptr;
    const auto find = [&](auto& function, const char* name) { all = all && (function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(found(name))) != nullptr; };
    find(s->create_queue, "wl_display_create_queue"), find(s->destroy_queue, "wl_event_queue_destroy"), find(s->wrap, "wl_proxy_create_wrapper"), find(s->unwrap, "wl_proxy_wrapper_destroy");
    find(s->set_queue, "wl_proxy_set_queue"), find(s->roundtrip, "wl_display_roundtrip_queue"), find(s->flush, "wl_display_flush"), find(s->says, "wl_proxy_marshal");
    find(s->makes, "wl_proxy_marshal_constructor"), find(s->binds, "wl_proxy_marshal_constructor_versioned"), find(s->listens, "wl_proxy_add_listener"), find(s->destroys, "wl_proxy_destroy");
    find(s->version, "wl_proxy_get_version");
    find(s->registry_interface, "wl_registry_interface"), find(s->shm_interface, "wl_shm_interface"), find(s->pool_interface, "wl_shm_pool_interface"), find(s->buffer_interface, "wl_buffer_interface");
    if (!all) return nullptr;
    s->display = display, s->read = std::move(read);
    // What there is, is asked in a queue of our own, so that nobody else's events are dispatched here.
    void* const queue = s->create_queue(display);
    auto* const asks  = static_cast<Proxy*>(s->wrap(display));
    if (!queue || !asks) return nullptr;
    s->set_queue(asks, queue);
    auto* const registry = s->makes(asks, display_get_registry, s->registry_interface, nullptr);
    s->unwrap(asks);
    static void (*there[])() = {reinterpret_cast<void (*)()>(+[](void* self, Proxy* from, std::uint32_t number, const char* interface, std::uint32_t) {
                                    auto& of = *static_cast<State*>(self);
                                    if (of.shm || std::string_view{interface} != "wl_shm") return;
                                    // It is born with all the others, whose dispatching tells of ours: what comes of it before this returns is not in the queue that goes.
                                    auto* const asks = static_cast<Proxy*>(of.wrap(from));
                                    if (!asks) return;
                                    of.set_queue(asks, nullptr);
                                    of.shm = of.binds(asks, registry_bind, of.shm_interface, 1, number, of.shm_interface->name, 1u, nullptr);
                                    of.unwrap(asks);
                                }),
                                reinterpret_cast<void (*)()>(+[](void*, Proxy*, std::uint32_t) {})};
    s->listens(registry, there, s.get());
    s->roundtrip(display, queue);
    s->destroys(registry), s->destroy_queue(queue);
    if (!s->shm) return nullptr;
    return std::unique_ptr<Compositor>{new Compositor{std::move(s)}};
}

Compositor::Compositor(std::unique_ptr<State> state) : state_{std::move(state)} {}
Compositor::~Compositor() = default;

Compositor::Way Compositor::puts(void* surface, const Picture& picture, std::span<const Rect> changed, std::int32_t width, std::int32_t height, bool opaque, std::uint64_t by) {
    auto& s  = *state_;
    auto& on = s.surfaces[surface];
    // Another picture than the last: what ours have of it is old there.
    for (auto& each : on.ours)
        if (each->lacks) each->lacks->append_range(changed);
    const auto w = static_cast<std::int32_t>(picture.width), h = static_cast<std::int32_t>(picture.height);
    struct stat is {};
    // A surface is as large as what it is given, so a picture of another size is not given; nor one beyond its memory, which ends this program.
    const bool there = !on.keeps && w == width && h == height && picture.stride % 4 == 0 && picture.offset % 4 == 0 && picture.offset <= std::numeric_limits<std::int32_t>::max() && picture.memory->file().file()
                       && ::fstat(State::descriptor(*picture.memory), &is) == 0 && picture.offset + std::uint64_t{picture.stride} * picture.height <= static_cast<std::uint64_t>(is.st_size);
    if (there) {
        std::erase_if(on.programs, [&](const auto& b) { return !b->busy && (b->of.expired() || b->width != w || b->height != h); });
        auto at = std::ranges::find_if(on.programs, [&](const auto& b) { return b->of.lock() == picture.memory && b->offset == picture.offset && b->stride == picture.stride && b->width == w && b->height == h && b->opaque == opaque; });
        if (at == on.programs.end())
            if (auto made = s.buffer(surface, picture.memory, picture.offset, picture.stride, w, h, opaque)) {
                // A program that draws everywhere in its memory is not followed without an end.
                if (on.programs.size() >= 8) std::erase_if(on.programs, [](const auto& b) { return !b->busy; });
                at = on.programs.insert(on.programs.end(), std::move(made));
            }
        if (at != on.programs.end() && !(*at)->busy) {
            (*at)->waited = true, on.picture = picture, on.by = by, on.replaced = false;
            return s.shows(surface, **at, changed), Way::read_there;
        }
    }
    return s.copies(surface, picture, changed, width, height, opaque);
}
std::optional<std::uint64_t> Compositor::due() const {
    std::optional<std::uint64_t> first;
    for (const auto& [surface, on] : state_->surfaces)
        if (on.by) first = std::min(first.value_or(on.by), on.by);
    return first;
}
void Compositor::looks(std::uint64_t now) {
    auto& s = *state_;
    for (auto& [surface, on] : s.surfaces) {
        if (!on.by || on.by > now) continue;
        if (!std::exchange(on.replaced, true)) {
            on.keeps = true, on.by = now + kPatience;
            const auto [width, height, opaque] = on.is;
            const Rect all{0, 0, width, height};
            s.copies(surface, *on.picture, {&all, 1}, width, height, opaque);
        } else {
            on.by = 0, on.picture.reset();
            for (const auto& each : on.programs)
                if (std::exchange(each->waited, false)) s.read(surface);
        }
    }
}

Compositor::Way Compositor::State::copies(void* surface, const Picture& picture, std::span<const Rect> changed, std::int32_t width, std::int32_t height, bool opaque) {
    auto& on = surfaces[surface];
    std::erase_if(on.ours, [&](const auto& b) { return !b->busy && (b->width != width || b->height != height || b->opaque != opaque); });
    const auto fits = [&](const auto& b) { return b->width == width && b->height == height && b->opaque == opaque; };
    auto at = std::ranges::find_if(on.ours, [&](const auto& b) { return !b->busy && fits(b); });
    // Who gives none of them back is not given one more each time, but the one it has had for the longest.
    if (at == on.ours.end() && std::ranges::count_if(on.ours, fits) >= 4) at = std::ranges::find_if(on.ours, fits), at = std::ranges::rotate(at, at + 1, on.ours.end()).begin();
    if (at == on.ours.end()) {
        const auto unit = link::Shared::unit(), bytes = (std::uint64_t{4} * static_cast<std::uint32_t>(width) * static_cast<std::uint32_t>(height) + unit - 1) / unit * unit;
        auto memory = link::Shared::make(bytes);
        if (!memory) return Way::none;
        auto made = buffer(surface, *memory, 0, static_cast<std::uint32_t>(width) * 4, width, height, opaque);
        if (!made) return Way::none;
        made->own = *std::move(memory);
        at = on.ours.insert(on.ours.end(), std::move(made));
    }
    auto&      to  = **at;
    const auto row = [&](std::int32_t y) { return reinterpret_cast<std::uint32_t*>(to.own->bytes().data() + static_cast<std::size_t>(y) * to.stride); };
    const auto covered = Rect{0, 0, std::min(static_cast<std::int32_t>(picture.width), width), std::min(static_cast<std::int32_t>(picture.height), height)};
    if (!to.lacks) {
        // What the picture does not cover is black, or nothing where the user has the border.
        std::ranges::fill(std::span(row(0), std::size_t(width) * std::size_t(height)), opaque ? 0xff000000u : 0u);
        to.lacks = std::vector{covered};
    }
    for (const auto& r : *to.lacks) {
        const auto left = std::max(r.x, 0), right = std::min(r.x + r.width, covered.width), top = std::max(r.y, 0), foot = std::min(r.y + r.height, covered.height);
        for (auto y = top; left < right && y < foot; ++y) picture.row(left, y, {row(y) + left, static_cast<std::size_t>(right - left)});
    }
    to.lacks->clear();
    return shows(surface, to, changed), Way::copied;
}

void Compositor::stays(void* surface) { state_->says(static_cast<Proxy*>(surface), surface_commit), state_->flush(state_->display); }
void Compositor::gone(void* surface) { state_->surfaces.erase(surface); }

#else

struct Compositor::State {};
std::unique_ptr<Compositor> Compositor::upon(void*, const Found&, std::function<void(void*)>) { return nullptr; }
Compositor::Compositor(std::unique_ptr<State> state) : state_{std::move(state)} {}
Compositor::~Compositor() = default;
Compositor::Way Compositor::puts(void*, const Picture&, std::span<const Rect>, std::int32_t, std::int32_t, bool, std::uint64_t) { return Way::none; }
std::optional<std::uint64_t> Compositor::due() const { return std::nullopt; }
void Compositor::looks(std::uint64_t) {}
void Compositor::stays(void*) {}
void Compositor::gone(void*) {}

#endif

}  // namespace openhal::display
