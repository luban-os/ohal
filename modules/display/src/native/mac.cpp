// openhal.display.mac, by the C interface of the system's Objective-C. It is compiled everywhere, so that a fault in it is seen everywhere.
module openhal.display.mac;

import std;

namespace openhal::display {

namespace {

using Object = void*;
struct Box { double x, y, width, height; };    // CGRect
constexpr std::uint32_t kBlueFirst = 0x42475241;    // 'BGRA'
constexpr std::uint32_t kSizable = 2 | 16;          // kCALayerWidthSizable, kCALayerHeightSizable

}  // namespace

struct Layer::State {
    // Memory the composer reads. Two take turns, and a third where it is slow to let one go: what is written while it is read is seen half done.
    struct Memory {
        Object            surface { nullptr };
        std::uint32_t     width { 0 }, height { 0 };
        std::uint64_t     given { 0 };    // when it was last
        bool              whole { true };    // it lacks all of the last picture,
        std::vector<Rect> lacks;             // or this
    };

    Object (*class_of)(const char*) { nullptr };
    Object (*name_of)(const char*) { nullptr };
    void (*send)() { nullptr };    // objc_msgSend, of the type each call has
    Object (*pool)() { nullptr };
    void (*drains)(Object) { nullptr };
    Object (*makes)(Object) { nullptr };    // IOSurfaceCreate
    int (*locks)(Object, std::uint32_t, std::uint32_t*) { nullptr };
    int (*unlocks)(Object, std::uint32_t, std::uint32_t*) { nullptr };
    void* (*begins)(Object) { nullptr };
    std::size_t (*stride_of)(Object) { nullptr };
    bool (*is_read)(Object) { nullptr };    // IOSurfaceIsInUse
    void (*says)(Object, Object, Object) { nullptr };    // IOSurfaceSetValue
    Object (*space)(Object) { nullptr };                 // CGColorSpaceCreateWithName
    Object (*describes)(Object) { nullptr };             // CGColorSpaceCopyPropertyList
    void (*lets_go)(Object) { nullptr };                 // CFRelease
    std::array<Object, 4> words {};                      // the names of an IOSurface's width, height, bytes of a pixel and format
    Object                coloured { nullptr };          // … and of its colours
    Object                srgb { nullptr };              // what these are

    Object                layer { nullptr };
    std::array<Memory, 3> memories;
    std::uint64_t         turns { 0 };
    float                 density { 0 };
    Box                   is {};

    State() = default;
    State(const State&) = delete;
    State& operator=(const State&) = delete;
    ~State() {
        for (auto& each : memories) lets_go_of(each);
        if (srgb) lets_go(srgb);
    }

    template <class R = Object, class... A> R tells(Object who, const char* what, A... with) const {
        return reinterpret_cast<R (*)(Object, Object, A...)>(send)(who, name_of(what), with...);
    }
    Object text(const char* of) const { return tells(class_of("NSString"), "stringWithUTF8String:", of); }

    bool finds(const Found& found) {
        const auto one = [&]<class F>(F& function, const char* name) { return (function = reinterpret_cast<F>(found(name))) != nullptr; };
        const auto word = [&](Object& object, const char* name) {
            auto* const at = static_cast<Object*>(found(name));
            return at && (object = *at) != nullptr;
        };
        Object named = nullptr;
        if (!(one(class_of, "objc_getClass") && one(name_of, "sel_registerName") && one(send, "objc_msgSend") && one(pool, "objc_autoreleasePoolPush") && one(drains, "objc_autoreleasePoolPop")
              && one(makes, "IOSurfaceCreate") && one(locks, "IOSurfaceLock") && one(unlocks, "IOSurfaceUnlock") && one(begins, "IOSurfaceGetBaseAddress") && one(stride_of, "IOSurfaceGetBytesPerRow")
              && one(is_read, "IOSurfaceIsInUse") && one(says, "IOSurfaceSetValue") && one(space, "CGColorSpaceCreateWithName") && one(describes, "CGColorSpaceCopyPropertyList") && one(lets_go, "CFRelease")
              && word(words[0], "kIOSurfaceWidth") && word(words[1], "kIOSurfaceHeight") && word(words[2], "kIOSurfaceBytesPerElement") && word(words[3], "kIOSurfacePixelFormat")
              && word(coloured, "kIOSurfaceColorSpace") && word(named, "kCGColorSpaceSRGB") && class_of("CALayer") && class_of("CATransaction"))) return false;
        // Without it the numbers are taken for the monitor's own colours, and are brighter than they are elsewhere where that has more of them.
        if (const auto one_space = space(named)) srgb = describes(one_space), lets_go(one_space);
        return true;
    }

    void lets_go_of(Memory& memory) {
        if (memory.surface) lets_go(memory.surface);    // the layer keeps the one it shows
        memory = {};
    }
    // One of this size that nobody reads, of those the one that lacks least; else a new one. Where all are read the oldest: nobody waits for that.
    Memory* next(std::uint32_t width, std::uint32_t height) {
        for (auto& each : memories)
            if (each.surface && (each.width != width || each.height != height)) lets_go_of(each);
        const auto is_shown = [&](const Memory& each) { return each.surface && each.given == turns; };
        Memory*    best     = nullptr;
        for (auto& each : memories)
            if (each.surface && !is_shown(each) && !is_read(each.surface) && (!best || each.given > best->given)) best = &each;
        if (best) return best;
        best = &*std::ranges::min_element(memories, {}, &Memory::given);    // one that is not there yet was never given
        if (best->surface) return best;
        const auto  number = [&](std::uint32_t value) { return tells(class_of("NSNumber"), "numberWithUnsignedInt:", value); };
        const std::array values{number(width), number(height), number(4), number(kBlueFirst)};
        const Object     made = makes(tells(class_of("NSDictionary"), "dictionaryWithObjects:forKeys:count:", values.data(), words.data(), static_cast<unsigned long>(words.size())));
        if (!made) return nullptr;
        if (srgb) says(made, coloured, srgb);
        *best = {.surface = made, .width = width, .height = height};
        return best;
    }
    void has(Box place) {
        if (place.width == is.width && place.height == is.height) return;
        is = place;
        tells<void>(layer, "setFrame:", place);
    }
};

Layer::Layer(std::unique_ptr<State> state) : state_{std::move(state)} {}

std::unique_ptr<Layer> Layer::upon(void* window, int width, int height, bool opaque, const Found& found) {
    auto made = std::make_unique<State>();
    auto& it = *made;
    if (!window || !it.finds(found)) return nullptr;
    const Object pool = it.pool();
    const Object view = it.tells(window, "contentView");
    it.tells<void>(view, "setWantsLayer:", static_cast<signed char>(1));
    const Object beneath = it.tells(view, "layer");
    if (beneath) {
        const Object layer = it.layer = it.tells(it.tells(it.class_of("CALayer"), "alloc"), "init");
        it.tells<void>(layer, "setOpaque:", static_cast<signed char>(opaque));
        // A picture of another size than the window lies at its top left, as it is, and is not drawn larger.
        it.tells<void>(layer, "setContentsGravity:", it.text("topLeft"));
        it.tells<void>(layer, "setMasksToBounds:", static_cast<signed char>(1));
        // No change of it is played: the next picture is there, and the window's size is the picture's.
        const Object            none = it.tells(it.class_of("NSNull"), "null");
        const std::array        names{it.text("contents"), it.text("bounds"), it.text("position"), it.text("contentsScale"), it.text("onOrderIn")};
        std::array<Object, 5>   nones;
        nones.fill(none);
        it.tells<void>(layer, "setActions:", it.tells(it.class_of("NSDictionary"), "dictionaryWithObjects:forKeys:count:", nones.data(), names.data(), static_cast<unsigned long>(names.size())));
        it.tells<void>(beneath, "addSublayer:", layer);
        it.has({0, 0, static_cast<double>(width), static_cast<double>(height)});
        it.tells<void>(layer, "setAutoresizingMask:", kSizable);    // as large as the window, also before the next picture is
    }
    it.drains(pool);
    if (!beneath) return nullptr;
    return std::unique_ptr<Layer>(new Layer(std::move(made)));
}

Layer::~Layer() {
    auto&        it   = *state_;
    const Object pool = it.pool();
    if (it.layer) it.tells<void>(it.layer, "removeFromSuperlayer"), it.tells<void>(it.layer, "release");
    it.drains(pool);
}

bool Layer::puts(const Picture& picture, std::span<const Rect> changed, int width, int height, float density) {
    auto&        it   = *state_;
    const Object pool = it.pool();
    const bool   put  = [&] {
        for (auto& each : it.memories)
            if (!each.whole) {
                if (each.width != picture.width || each.height != picture.height || each.lacks.size() > 400) each.whole = true, each.lacks.clear();
                else each.lacks.append_range(changed);
            }
        auto* const to = it.next(picture.width, picture.height);
        if (!to || it.locks(to->surface, 0, nullptr) != 0) return false;
        auto* const at     = static_cast<std::byte*>(it.begins(to->surface));
        const auto  stride = it.stride_of(to->surface);
        const Rect  all{0, 0, static_cast<std::int32_t>(picture.width), static_cast<std::int32_t>(picture.height)};
        const auto  copies = [&](const Rect& r) {
            for (auto y = r.y; y < r.y + r.height; ++y)
                picture.row(r.x, y, {reinterpret_cast<std::uint32_t*>(at + stride * static_cast<std::size_t>(y)) + r.x, static_cast<std::size_t>(r.width)});
        };
        if (std::exchange(to->whole, false)) copies(all);
        else for (const auto& r : to->lacks) copies(r);
        to->lacks.clear(), to->given = ++it.turns;
        it.unlocks(to->surface, 0, nullptr);

        const Object transaction = it.class_of("CATransaction"), layer = it.layer;
        it.tells<void>(transaction, "begin");
        it.tells<void>(transaction, "setDisableActions:", static_cast<signed char>(1));
        it.has({0, 0, static_cast<double>(width), static_cast<double>(height)});
        if (std::exchange(it.density, density) != density) it.tells<void>(layer, "setContentsScale:", static_cast<double>(density));
        it.tells<void>(layer, "setContents:", to->surface);
        it.tells<void>(transaction, "commit");
        it.tells<void>(transaction, "flush");    // now, and not when this thread next waits for an event
        return true;
    }();
    it.drains(pool);
    return put;
}

}  // namespace openhal::display
