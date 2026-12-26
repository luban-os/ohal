// openhal.link.talk: a provider's half of a conversation, as it is for every class of devices (openhal §3): its hello, what
// is stated, the devices it told of, the memory its user gave, and the end.
export module openhal.link.talk;

import std;
export import openhal.link;
export import openhal.provider;

export namespace openhal::link {

// What a user said does not fit: the conversation ends with this reason (§3.12). Thrown while a message is carried out.
struct Misfit { std::string reason; };

// The memory a user gave, by its numbers. What `at` answers stays mapped for as long as it is held.
class Memories {
public:
    // What the provider does with it: it looks or writes at its own time, by its address, or knows how long it is and hands it on.
    enum class Use { looks, writes, hands_on };
    void take(const provider::Memory& memory, std::span<const Held> handles, Use use);
    // Its file is kept and read. One several depend upon does so: a user who makes a mapped file shorter ends who looks at it.
    void keep(const provider::Memory& memory, std::span<Held> handles);
    void forget(const provider::Forget& forget);
    std::shared_ptr<Shared> at(std::uint32_t memory) const;

private:
    static constexpr std::uint64_t kMostBytes = 8ull << 30;
    static constexpr std::size_t   kMost = 1024;
    void fits(const provider::Memory& memory, std::size_t handles) const;
    void adds(const provider::Memory& memory, std::expected<std::shared_ptr<Shared>, std::string> taken);

    std::map<std::uint32_t, std::shared_ptr<Shared>> all_;
    std::uint64_t                                    total_ { 0 };
};

// The parts of a provider: those it has, of which only what was given is stated (§3.8).
class Parts {
public:
    // `given` none: all it has.
    Parts(std::vector<std::string> has, std::span<const std::string> given);
    bool states(std::string_view part) const { return std::ranges::contains(all_, part); }
    const std::vector<std::string>& all() const { return all_; }

private:
    std::vector<std::string> all_;
};

provider::Hello hello(std::initializer_list<std::string_view> interfaces, const Parts& parts);

// Nanoseconds of the clock openhal's times are told by (§3.10).
std::uint64_t now();

}  // namespace openhal::link

module :private;

namespace openhal::link {

void Memories::fits(const provider::Memory& memory, std::size_t handles) const {
    if (memory.memory == 0 || all_.contains(memory.memory)) throw Misfit{std::format("a memory cannot have the number {}", memory.memory)};
    if (memory.bytes == 0 || memory.bytes % Shared::unit() != 0 || memory.bytes > kMostBytes - total_ || all_.size() >= kMost)
        throw Misfit{std::format("a memory cannot be {} bytes long", memory.bytes)};
    if (handles != 1) throw Misfit{"a memory came without its file"};
}

void Memories::adds(const provider::Memory& memory, std::expected<std::shared_ptr<Shared>, std::string> taken) {
    if (!taken) throw Misfit{taken.error()};
    total_ += memory.bytes;
    all_.emplace(memory.memory, *std::move(taken));
}

void Memories::take(const provider::Memory& memory, std::span<const Held> handles, Use use) {
    fits(memory, handles.size());
    adds(memory, use == Use::hands_on ? Shared::known(handles[0], memory.bytes) : Shared::map(handles[0], memory.bytes, use == Use::writes));
}

void Memories::keep(const provider::Memory& memory, std::span<Held> handles) {
    fits(memory, handles.size());
    adds(memory, Shared::keep(std::move(handles[0]), memory.bytes));
}

void Memories::forget(const provider::Forget& forget) {
    total_ -= at(forget.memory)->size();
    all_.erase(forget.memory);
}

std::shared_ptr<Shared> Memories::at(std::uint32_t memory) const {
    const auto found = all_.find(memory);
    if (found == all_.end()) throw Misfit{std::format("there is no memory {}", memory)};
    return found->second;
}

Parts::Parts(std::vector<std::string> has, std::span<const std::string> given) {
    for (auto& part : has)
        if (given.empty() || std::ranges::contains(given, part)) all_.push_back(std::move(part));
}

provider::Hello hello(std::initializer_list<std::string_view> interfaces, const Parts& parts) {
    provider::Hello h{.parts = parts.all(), .memory_unit = Shared::unit()};
    h.interfaces.assign(interfaces.begin(), interfaces.end());
    return h;
}

std::uint64_t now() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

}  // namespace openhal::link
