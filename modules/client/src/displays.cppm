// openhal.client.displays: a program's side of a provider of displays (openhal §3, §6): the conversation, the memory it shares,
// and the pictures of a display, which take turns.
export module openhal.client.displays;

import std;
export import openhal.display;
export import openhal.client.user;

export namespace openhal::client {

class Displays : public User {
public:
    // The provider OPENHAL_DISPLAY names, or `openhal-display` (§3.5). `woken` hears that something has come: it is called on a
    // thread of its own, or is the bell where whoever hears waits.
    static std::expected<std::shared_ptr<Displays>, std::string> open(link::Woken woken = {}, std::span<const std::string> words = {});
    // The provider at the other end.
    static std::expected<std::shared_ptr<Displays>, std::string> at(link::Provider provider, link::Woken woken = {});

    // False when the provider is gone. The handles stay the caller's.
    bool say(const display::Message& message, std::span<const link::Held> handles = {}) { return post(display::encode(message), handles); }
    // The next message, if there is one, or comes within so long. `handles`: where those that came with it are put.
    std::optional<display::Message> next(std::vector<link::Held>* handles = nullptr) { return wait(std::chrono::nanoseconds{0}, handles); }
    std::optional<display::Message> wait(std::chrono::nanoseconds most, std::vector<link::Held>* handles = nullptr);

private:
    using User::User;
};

// A picture to be drawn: rows of blue, green, red and opacity.
struct Canvas {
    std::span<std::byte>       bytes;
    std::uint32_t              stride { 0 }, width { 0 }, height { 0 };
    std::vector<display::Rect> stale;     // what others changed since this one was drawn; all of it when it is new
    std::uint32_t* row(std::uint32_t y) const { return reinterpret_cast<std::uint32_t*>(bytes.data() + std::size_t{stride} * y); }
};

// The pictures of one display: two, of which one is drawn while the other is seen (§6.5).
class Pictures {
public:
    Pictures(std::shared_ptr<Displays> of, std::uint32_t display) : of_{std::move(of)}, display_{display} {}

    // The next to be drawn, or none while the last one has not been shown, or without memory.
    std::optional<Canvas> next(std::uint32_t width, std::uint32_t height);
    // It is drawn: what of it is other than in the last one shown. Its number.
    std::uint64_t show(std::vector<display::Rect> changed);
    // In the place of one of these, a picture that lies in other memory of this provider's: it stays as it is until a later one is shown.
    std::uint64_t show(const Memory& memory, std::uint64_t offset, std::uint32_t stride, std::uint32_t width, std::uint32_t height);
    // The provider's answer; true when it is of these.
    bool shown(const display::Shown& shown);
    bool waits() const { return waits_; }

private:
    struct One {
        std::shared_ptr<Memory> memory;
        std::uint32_t                     width { 0 }, height { 0 };
    };
    std::shared_ptr<Displays>  of_;
    std::uint32_t              display_;
    std::array<One, 2>         two_;
    std::size_t                draws_ { 0 };
    std::vector<display::Rect> last_;            // what the last one changed
    bool                       waits_ { false };
    std::uint64_t              number_ { 0 };
};

}  // namespace openhal::client

module :private;

namespace openhal::client {

std::expected<std::shared_ptr<Displays>, std::string> Displays::open(link::Woken woken, std::span<const std::string> words) {
    return link::reach("OPENHAL_DISPLAY", "openhal-display", words).and_then([&](link::Provider provider) { return at(std::move(provider), std::move(woken)); });
}

std::expected<std::shared_ptr<Displays>, std::string> Displays::at(link::Provider provider, link::Woken woken) {
    std::shared_ptr<Displays> made{new Displays{std::move(provider), std::move(woken)}};
    return made->meet().transform([&] { return made; });
}

std::optional<display::Message> Displays::wait(std::chrono::nanoseconds most, std::vector<link::Held>* handles) {
    auto received = heard(most);
    if (!received) return std::nullopt;
    if (handles) *handles = std::move(received->handles);
    auto message = display::decode(received->bytes);
    if (!message) return provider::Ended{std::format("the displays' provider said what is no message: {}", message.error())};
    return *std::move(message);
}

std::optional<Canvas> Pictures::next(std::uint32_t width, std::uint32_t height) {
    if (waits_ || width == 0 || height == 0) return std::nullopt;
    auto& one = two_[draws_];
    const display::Rect all{0, 0, static_cast<std::int32_t>(width), static_cast<std::int32_t>(height)};
    const auto stride = width * 4;
    // What this one lacks is what the last one changed, where that was a picture of this size.
    const auto& before = two_[1 - draws_];
    const auto  fresh  = !one.memory || one.width != width || one.height != height || before.width != width || before.height != height;
    if (!one.memory || one.memory->bytes().size() < std::uint64_t{stride} * height) {
        auto memory = Memory::share(of_, std::uint64_t{stride} * height);
        if (!memory) return std::nullopt;
        one.memory = *std::move(memory);
    }
    one.width = width, one.height = height;
    return Canvas{one.memory->bytes(), stride, width, height, fresh ? std::vector{all} : last_};
}

std::uint64_t Pictures::show(std::vector<display::Rect> changed) {
    const auto& one = two_[draws_];
    of_->say(display::Frame{display_, ++number_, one.memory->id(), 0, one.width * 4, one.width, one.height, display::packed(changed)});
    if (changed.empty()) changed.push_back({0, 0, static_cast<std::int32_t>(one.width), static_cast<std::int32_t>(one.height)});
    last_  = std::move(changed);
    draws_ = 1 - draws_;
    waits_ = true;
    return number_;
}

std::uint64_t Pictures::show(const Memory& memory, std::uint64_t offset, std::uint32_t stride, std::uint32_t width, std::uint32_t height) {
    of_->say(display::Frame{display_, ++number_, memory.id(), offset, stride, width, height, {}});
    for (auto& one : two_) one.width = one.height = 0;    // neither has anything of it
    waits_ = true;
    return number_;
}

bool Pictures::shown(const display::Shown& shown) {
    if (shown.display != display_ || shown.number != number_) return false;
    waits_ = false;
    return true;
}

}  // namespace openhal::client
