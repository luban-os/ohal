// openhal.display.mac: a picture as the contents of a window's layer. What changed of it is copied into memory the system's own composer reads
// (an IOSurface), and that is given to the layer: no graphics card is asked for anything here, and no library of one is loaded.
export module openhal.display.mac;

import std;
import openhal.display.provider;

export namespace openhal::display {

class Layer {
public:
    // By name, out of the system's libraries; nothing where none has it, and then there is no layer.
    using Found = std::function<void*(const char* name)>;

    // Above what the window `window` (an NSWindow) has, as large as that is in its own units. `opaque`: what a picture says of its opacity does not count.
    static std::unique_ptr<Layer> upon(void* window, int width, int height, bool opaque, const Found& found);
    ~Layer();
    Layer(const Layer&) = delete;
    Layer& operator=(const Layer&) = delete;

    // The picture, at the window's top left, of which `changed` is other than in the one before. `density`: its pixels in one of the window's units.
    // It is read when this returns. False where the system gives no memory for it.
    bool puts(const Picture& picture, std::span<const Rect> changed, int width, int height, float density);

private:
    struct State;
    explicit Layer(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
};

}  // namespace openhal::display
