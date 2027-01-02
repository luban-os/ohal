// openhal.client.power: a program's side of a provider of power (openhal §14): what the computer runs by and its batteries, as they
// are now, for any thread.
export module openhal.client.power;

import std;
export import openhal.power;
export import openhal.client.user;

export namespace openhal::client {

class Power : public User {
public:
    // The provider OPENHAL_POWER names, or `openhal-power` (§3.5). `woken` is called, on a thread of its own, where something is other.
    static std::expected<std::shared_ptr<Power>, std::string> open(std::function<void()> woken = {}, std::span<const std::string> words = {});
    static std::expected<std::shared_ptr<Power>, std::string> at(link::Provider provider, std::function<void()> woken = {});
    ~Power() { leave(); }

    struct One {
        Device         device;
        power::Battery is;
    };
    // None before it was said, or where it was not given.
    std::optional<power::Supply> supply() const;
    std::vector<One> batteries() const;

private:
    Power(link::Provider provider, std::function<void()> woken) : User{std::move(provider), [this] { hear(); }}, other_{std::move(woken)} {}
    void hear();

    std::function<void()>        other_;
    mutable std::mutex           mutex_;
    bool                         met_ { false };
    std::optional<power::Supply> supply_;
    std::map<std::uint32_t, One> there_;
};

}  // namespace openhal::client

module :private;

namespace openhal::client {

std::expected<std::shared_ptr<Power>, std::string> Power::open(std::function<void()> woken, std::span<const std::string> words) {
    return link::reach("OPENHAL_POWER", "openhal-power", words).and_then([&](link::Provider provider) { return at(std::move(provider), std::move(woken)); });
}

std::expected<std::shared_ptr<Power>, std::string> Power::at(link::Provider provider, std::function<void()> woken) {
    std::shared_ptr<Power> made{new Power{std::move(provider), std::move(woken)}};
    if (auto met = made->meet(); !met) return std::unexpected(met.error());
    if (!std::ranges::contains(made->hello().interfaces, power::kInterface)) return std::unexpected("the provider has no power");
    {
        const std::lock_guard held{made->mutex_};
        made->met_ = true;
    }
    made->hear();
    return made;
}

void Power::hear() {
    bool other = false;
    {
        const std::lock_guard held{mutex_};
        if (!met_) return;
        while (const auto received = heard(std::chrono::nanoseconds{0})) {
            const auto message = power::decode(received->bytes);
            if (!message) { end(); break; }
            other = true;
            if (const auto* there = std::get_if<provider::There>(&*message)) there_[there->number].device = there->device;
            else if (const auto* gone = std::get_if<provider::Gone>(&*message)) there_.erase(gone->number);
            else if (const auto* supply = std::get_if<power::Supply>(&*message)) supply_ = *supply;
            else if (const auto* battery = std::get_if<power::Battery>(&*message); battery && there_.contains(battery->device)) there_[battery->device].is = *battery;
        }
    }
    if (other && other_) other_();
}

std::optional<power::Supply> Power::supply() const {
    const std::lock_guard held{mutex_};
    return supply_;
}

std::vector<Power::One> Power::batteries() const {
    const std::lock_guard held{mutex_};
    return there_ | std::views::values | std::views::filter([](const One& one) { return one.is.device != 0; }) | std::ranges::to<std::vector>();
}

}  // namespace openhal::client
