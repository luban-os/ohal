// openhal.display.evdev: the input devices of a Linux system as its input layer gives them, for a provider that has the
// system to itself. Empty on every other system.
module;
#ifdef __linux__
#include <linux/input.h>
#include <unistd.h>
#endif

export module openhal.display.evdev;

import std;
export import openhal.display.provider;

#ifdef __linux__

export namespace openhal::display {

// Closed with this.
class Descriptor {
public:
    Descriptor() = default;
    explicit Descriptor(int fd) : fd_{fd} {}
    Descriptor(Descriptor&& o) noexcept : fd_{std::exchange(o.fd_, -1)} {}
    Descriptor& operator=(Descriptor&& o) noexcept { return std::swap(fd_, o.fd_), *this; }
    ~Descriptor() { if (fd_ >= 0) ::close(fd_); }
    explicit operator bool() const { return fd_ >= 0; }
    int get() const { return fd_; }

private:
    int fd_ { -1 };
};

// Everything of a person's hands. A device that comes is told of, and one that goes.
class Hands {
public:
    // Those there are now; `next` gives each a number.
    explicit Hands(std::function<std::uint32_t()> next);
    bool any() const { return !devices_.empty(); }
    bool any_gamepad() const;

    // `upon`: the display a position is upon, as nothing says it of a device.
    void begin(Talk& talk, std::function<std::uint32_t()> upon);
    void descriptors(std::vector<int>& out) const;
    // What came by one of them, said.
    void read(int descriptor);
    void effect(const input::Effect& effect);
    // Of which kinds somebody hears. A gamepad nobody does is known and not open.
    void listens(std::uint32_t kinds);

private:
    struct Range { std::int32_t least { 0 }, most { 0 }; };
    // Fingers upon a pad that moves a pointer.
    struct Pad {
        std::array<std::optional<std::pair<std::int32_t, std::int32_t>>, 5> now, before;
        std::size_t slot { 0 };
        double      rest_x { 0 }, rest_y { 0 };
    };
    struct Device {
        std::string                    path;
        Descriptor                     fd;
        std::uint32_t                  number { 0 };
        openhal::Device                known;
        input::Capabilities            can;
        std::map<std::uint16_t, Range> ranges;           // of positions, which are told from 0 to 32767
        std::optional<Pad>             pad;
        bool                           fine_wheel { false }, lost { false }, bound { false };
        std::vector<input::Event>      gathered;         // until the report is whole
        std::int16_t                   shaking { -1 };   // the system's number of the effect
    };

    std::optional<Device> opened(const std::string& path);
    void look();
    void opens(Device& device);
    void say(Device& device);
    void read(Device& device);
    void take(Device& device, const input_event& e);
    void whole(Device& device, std::uint64_t when);
    void pad_moved(Device& device);

    std::function<std::uint32_t()> next_, upon_;
    Talk*                          talk_ { nullptr };
    Descriptor                     watch_;
    bool                           gamepads_ { false };
    std::vector<Device>            devices_;
};

}  // namespace openhal::display

#endif
