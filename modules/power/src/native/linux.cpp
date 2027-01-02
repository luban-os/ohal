// What a computer runs by, on Linux: the kernel's files, and its word that a supply is other than it was.
module;

#include <cerrno>
#include <linux/netlink.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

module openhal.power.system;

import std;
import openhal.power.files;

namespace openhal::power {

namespace {

// The kernel's events of its devices, which any program may hear. Within a network namespace of a person's own it says none, and then
// what is not told is looked for.
class Events {
public:
    explicit Events(std::function<void()> woken) {
        socket_ = ::socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_KOBJECT_UEVENT);
        sockaddr_nl all{};
        all.nl_family = AF_NETLINK, all.nl_groups = 1;
        if (socket_ < 0 || ::bind(socket_, reinterpret_cast<const sockaddr*>(&all), sizeof all) != 0) return;
        ends_  = ::eventfd(0, EFD_CLOEXEC);
        hears_ = std::jthread{[this, woken = std::move(woken)] {
            pollfd both[]{{socket_, POLLIN, 0}, {ends_, POLLIN, 0}};
            for (char event[4096];;) {
                if (::poll(both, 2, -1) < 0 && errno != EINTR) return;
                if (both[1].revents != 0) return;
                bool ours = false;
                for (ssize_t n; (n = ::recv(socket_, event, sizeof event, 0)) > 0;) ours |= std::string_view(event, static_cast<std::size_t>(n)).contains("SUBSYSTEM=power_supply");
                if (ours) woken();
            }
        }};
    }
    ~Events() {
        const std::uint64_t one = 1;
        if (ends_ >= 0) std::ignore = ::write(ends_, &one, sizeof one);
        if (hears_.joinable()) hears_.join();
        if (ends_ >= 0) ::close(ends_);
        if (socket_ >= 0) ::close(socket_);
    }
    Events(const Events&) = delete;
    Events& operator=(const Events&) = delete;

private:
    int          socket_ { -1 }, ends_ { -1 };
    std::jthread hears_;
};

class Kernel final : public Backend {
public:
    Now now() override { return by_files("/sys"); }
    std::shared_ptr<void> tells(std::function<void()> woken) override { return std::make_shared<Events>(std::move(woken)); }
    // Many a driver says that it was plugged in and not that it is a hundredth emptier; and of a mode nobody says.
    std::optional<std::chrono::milliseconds> looks() const override { return std::chrono::seconds{30}; }
};

}  // namespace

std::unique_ptr<Backend> by_system() { return std::make_unique<Kernel>(); }

}  // namespace openhal::power
