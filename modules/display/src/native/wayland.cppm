// openhal.display.wayland: a picture that lies in its program's memory, put into a window by a compositor that reads it there. The file of the
// memory is given to the compositor once (wl_shm); after that a frame is a few words, and nobody here reads a pixel.
//
// A compositor may keep a picture until the next one comes. It is then shown from a copy of ours, for the program waits to have its memory back; and
// from the program's memory again, once it gives a copy back of itself. One that keeps even so what it was given before, as it may for a window it
// does not draw, is waited for a second more, and then not any longer: at worst somebody sees a picture that is half drawn.
export module openhal.display.wayland;

import std;
import openhal.display.provider;

export namespace openhal::display {

class Compositor {
public:
    // By name, out of the library the window system itself was loaded from; nothing where none has it.
    using Found = std::function<void*(const char* name)>;

    // Upon the connection `display` (a wl_display), whose events are dispatched by whoever has it. `read` is told of the surface whose picture was read
    // in its program's memory, once for each, as those events are, or as `looks` gives one up. None where the other side takes no memory.
    static std::unique_ptr<Compositor> upon(void* display, const Found& found, std::function<void(void* surface)> read);
    ~Compositor();
    Compositor(const Compositor&) = delete;
    Compositor& operator=(const Compositor&) = delete;

    enum class Way { none, copied, read_there };
    // The picture, at the top left of the surface `surface` (a wl_surface) of `width` by `height` pixels, of which `changed` is other than in the one
    // before. `read_there`: `read` is told of it later, and a compositor has until `by` for it. `none`: there is no memory for a copy.
    Way puts(void* surface, const Picture& picture, std::span<const Rect> changed, std::int32_t width, std::int32_t height, bool opaque, std::uint64_t by);
    // When the first of them is late, by openhal.link's clock; and what is done for those that are by now.
    std::optional<std::uint64_t> due() const;
    void looks(std::uint64_t now);
    static constexpr std::uint64_t kPatience = 1'000'000'000;    // for a picture that another has taken the place of
    // The picture is the one it has. What was said of the surface beside that counts from now on, such as a border that lies over it.
    void stays(void* surface);
    void gone(void* surface);

private:
    struct State;
    explicit Compositor(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
};

}  // namespace openhal::display
