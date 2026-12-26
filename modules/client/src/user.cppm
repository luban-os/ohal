// openhal.client.user: what a program's side of a provider is, whichever class of devices it has (openhal §3): the first
// words, what is said and heard, and the memory both share. Any thread says; one hears.
export module openhal.client.user;

import std;
export import openhal.link;
export import openhal.provider;

export namespace openhal::client {

class User {
public:
    const provider::Hello& hello() const { return hello_; }
    const std::vector<std::string>& parts() const { return hello_.parts; }
    bool does(std::string_view part) const { return std::ranges::contains(hello_.parts, part); }
    bool over() const { return inbox_->over(); }
    // Ends the conversation: whoever waits is let go.
    void end() { provider_.end->shut(); }
    // False when the provider is gone. The handles stay the caller's.
    bool post(std::span<const std::byte> message, std::span<const link::Held> handles = {}) { return provider_.end->send(message, handles); }

protected:
    // `woken` is called, on a thread of its own, when something has come.
    User(link::Provider provider, std::function<void()> woken) : provider_{std::move(provider)}, inbox_{std::in_place, provider_.end, std::move(woken)} {}
    ~User() = default;
    // Nothing is heard after this, and `woken` is not called: for one whose `woken` is its own.
    void leave() { inbox_.reset(); }
    // The hello, or why there is none; before anything else is heard.
    std::expected<void, std::string> meet();
    std::optional<link::Received> heard(std::chrono::nanoseconds most) { return inbox_->wait(most); }

private:
    friend class Memory;
    link::Provider             provider_;
    provider::Hello            hello_;
    std::atomic<std::uint32_t> next_ { 1 };
    std::optional<link::Inbox> inbox_;
};

// Memory the provider knows by a number, until it is let go.
class Memory {
public:
    // `bytes` or a little more.
    static std::expected<std::shared_ptr<Memory>, std::string> share(std::shared_ptr<User> with, std::uint64_t bytes);
    ~Memory();
    std::uint32_t        id() const { return id_; }
    std::span<std::byte> bytes() const { return shared_->bytes(); }

private:
    Memory(std::shared_ptr<User> with, std::uint32_t id, std::shared_ptr<link::Shared> shared) : with_{std::move(with)}, id_{id}, shared_{std::move(shared)} {}
    std::shared_ptr<User>         with_;
    std::uint32_t                 id_;
    std::shared_ptr<link::Shared> shared_;
};

}  // namespace openhal::client

module :private;

namespace openhal::client {

std::expected<void, std::string> User::meet() {
    const auto received = inbox_->wait(std::chrono::seconds{20});
    if (!received) return std::unexpected("the provider says nothing");
    const auto first = wire::decode<provider::Common>(received->bytes);
    if (const auto* refused = first ? std::get_if<provider::Refused>(&*first) : nullptr)
        return std::unexpected(refused->reasons.empty() ? std::string{"the provider refuses"} : refused->reasons.front());
    const auto* hello = first ? std::get_if<provider::Hello>(&*first) : nullptr;
    if (!hello || hello->protocol != provider::kProtocol) return std::unexpected("the provider does not say what it does");
    hello_ = *hello;
    return {};
}

std::expected<std::shared_ptr<Memory>, std::string> Memory::share(std::shared_ptr<User> with, std::uint64_t bytes) {
    const auto unit = std::max(with->hello_.memory_unit, link::Shared::unit());
    auto shared = link::Shared::make((bytes + unit - 1) / unit * unit);
    if (!shared) return std::unexpected(shared.error());
    const auto id = with->next_++;
    if (!with->post(wire::encode(provider::Common{provider::Memory{id, (*shared)->bytes().size()}}), std::span(&(*shared)->file(), 1)))
        return std::unexpected("the provider is gone");
    return std::shared_ptr<Memory>(new Memory(std::move(with), id, *std::move(shared)));
}

Memory::~Memory() { with_->post(wire::encode(provider::Common{provider::Forget{id_}})); }

}  // namespace openhal::client
