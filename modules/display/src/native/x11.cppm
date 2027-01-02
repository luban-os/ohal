// openhal.display.x11: a picture that lies in its program's memory, put into a window by an X server that reads it there. The file of the memory
// is given to the server once (MIT-SHM 1.2); after that a frame is one request, and nobody here reads a pixel.
//
// A program may make its memory shorter while it is read, unless it is sealed. A server that takes files guards itself: it goes on, and
// knows the memory no more. What it is asked of it then is an error, which ends this program, and with it the windows of who did it, alone.
export module openhal.display.x11;

import std;
import openhal.display.provider;

export namespace openhal::display {

// By name, out of the libraries the window system itself was loaded from; nothing where none has it.
using Found = std::function<void*(const char* name)>;

// A window that is about to be shown does not ask for the keyboard: who was typed to still is.
void leaves_the_keyboard(void* display, unsigned long window, const Found& found);

class Shares {
public:
    // Upon the connection `display` (Xlib's). None where the server is another machine's, or takes no files.
    static std::unique_ptr<Shares> upon(void* display, const Found& found);
    ~Shares();
    Shares(const Shares&) = delete;
    Shares& operator=(const Shares&) = delete;

    // What changed of a picture goes into the window, where the picture lies. False: this one is to be shown another way. Its pixels are blue, green, red and
    // opacity, as the window's are, `depth` bits of them. What is read of it is said by an event of the server's.
    bool puts(unsigned long window, unsigned depth, const Picture& picture, std::span<const Rect> changed);
    // The window whose picture was read, where an event says so.
    std::optional<unsigned long> read_by(const void* event) const;
    void gone(unsigned long window);

private:
    struct State;
    explicit Shares(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
};

}  // namespace openhal::display
