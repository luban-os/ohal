// openhal.gpu.objects: the objects a program has in the driver, by the numbers it gave them. A command names them so, and
// only one of the kind it means is found: a number is never the driver's own handle.
module;
#include <vulkan/vulkan_core.h>
export module openhal.gpu.objects;

import std;
import luban.venus;
import openhal.gpu.memory;

export namespace openhal::gpu {

// What a program is shown of a card's memory. Memory a program maps is always the program's own file, which the driver has
// to take: of the driver's types those the host sees are shown only where that can be done.
struct Types {
    VkPhysicalDeviceMemoryProperties          shown {};
    std::array<std::uint32_t, VK_MAX_MEMORY_TYPES> real {};     // the driver's type of each that is shown
    std::uint32_t                             shared { 0 };     // those shown whose memory is the program's, as bits
    VkDeviceSize                              unit { 4096 };    // which it is given in

    // The types shown of the driver's `bits`: without the shared ones where `shares` is false.
    std::uint32_t of(std::uint32_t bits, bool shares) const {
        std::uint32_t out = 0;
        for (std::uint32_t i = 0; i < shown.memoryTypeCount; ++i)
            if ((bits >> real[i] & 1) && (shares || !(shared >> i & 1))) out |= 1u << i;
        return out;
    }
};

// What the commands of an instance, a card or a device are carried out with.
struct Side {
    luban::venus::Functions vk;
    VkInstance              instance {};
    VkPhysicalDevice        card {};
    Types                   types;
    std::shared_ptr<const Side> of;    // a device's card, which answers what is asked of a card
};

template <class H> std::uint64_t bits_of(H handle) {
    if constexpr (std::is_pointer_v<H>) return reinterpret_cast<std::uintptr_t>(handle);
    else return handle;
}
template <class H> H handle_of(std::uint64_t bits) {
    if constexpr (std::is_pointer_v<H>) return reinterpret_cast<H>(static_cast<std::uintptr_t>(bits));
    else return bits;
}

struct Entry {
    VkObjectType                type { VK_OBJECT_TYPE_UNKNOWN };
    std::uint64_t               handle { 0 };
    std::shared_ptr<const Side> side;            // of the kinds commands are given to
    std::shared_ptr<Shared>     memory;          // which it uses
    bool                        shares { true }; // an image or a buffer that may lie in shared memory
};

// All of them, for all threads.
class Objects {
public:
    std::optional<Entry> find(std::uint64_t number) const {
        const std::shared_lock lock(mutex_);
        const auto at = all_.find(number);
        return at == all_.end() ? std::nullopt : std::optional(at->second);
    }
    // Of a kind commands are not given to: its handle, or 0.
    std::uint64_t handle(std::uint64_t number, VkObjectType type) const {
        const std::shared_lock lock(mutex_);
        const auto at = all_.find(number);
        return at == all_.end() || at->second.type != type ? 0 : at->second.handle;
    }
    // `pool` is the number of what it goes with, or 0.
    void put(std::uint64_t number, Entry entry, std::uint64_t pool = 0) {
        const std::unique_lock lock(mutex_);
        all_[number] = std::move(entry);
        if (pool) pools_[pool].push_back(number);
        ++changes_;
    }
    void remove(std::uint64_t number) {
        std::optional<Entry> last;    // what it held goes after the lock
        const std::unique_lock lock(mutex_);
        if (const auto at = all_.find(number); at != all_.end()) {
            last = std::move(at->second);
            all_.erase(at);
        }
        empty(number);
        pools_.erase(number);
        ++changes_;
    }
    void reset(std::uint64_t pool) {
        const std::unique_lock lock(mutex_);
        empty(pool);
        ++changes_;
    }
    // Every time one is put or removed: what was found before may be another since.
    std::uint64_t changes() const { return changes_.load(std::memory_order_acquire); }

private:
    void empty(std::uint64_t pool) {
        const auto in = pools_.find(pool);
        if (in == pools_.end()) return;
        for (const auto number : in->second) all_.erase(number);
        in->second.clear();
    }

    mutable std::shared_mutex                                    mutex_;
    std::unordered_map<std::uint64_t, Entry>                     all_;
    std::unordered_map<std::uint64_t, std::vector<std::uint64_t>> pools_;
    std::atomic<std::uint64_t>                                   changes_ { 0 };
};

// The objects one command names, as luban.venus's reader asks for them and its writer names them again.
class Named {
public:
    explicit Named(Objects& objects) : objects_(objects) {}

    void clear() {
        known.clear();
        yet.clear();
        made.clear();
    }

    template <class T> T find(std::uint64_t number) {
        using Kind = luban::venus::Object<std::remove_const_t<T>>;
        known.push_back(number);
        if constexpr (Kind::dispatchable) {
            // Most commands go to the command buffer the one before went to.
            if (number != last_ || objects_.changes() != changes_) {
                changes_   = objects_.changes();
                auto entry = objects_.find(number);
                last_      = entry && entry->type == Kind::type ? number : 0;
                handle_    = last_ ? entry->handle : 0;
                if (last_) last_side_ = std::move(entry->side);
                last_type_ = Kind::type;
            }
            if (last_type_ != Kind::type || !last_) return {};
            if (known.size() == 1 && side != last_side_) side = last_side_;
            return handle_of<T>(handle_);
        }
        else return handle_of<T>(objects_.handle(number, Kind::type));
    }
    template <class T> T fresh(std::uint64_t number) {
        yet.push_back(number);
        return {};
    }
    template <class T> std::uint64_t number_of(T handle) const {
        const auto at = std::ranges::find(made, bits_of(handle), &std::pair<std::uint64_t, std::uint64_t>::first);
        return at == made.end() ? 0 : at->second;
    }

    std::vector<std::uint64_t>                           known;    // the numbers of those it names
    std::vector<std::uint64_t>                           yet;      // and of those it is to make, in their order
    std::vector<std::pair<std::uint64_t, std::uint64_t>> made;     // which were made: handle and number
    std::shared_ptr<const Side>                          side;     // of the first

private:
    Objects&                    objects_;
    std::uint64_t               last_ { 0 }, handle_ { 0 }, changes_ { 0 };
    VkObjectType                last_type_ { VK_OBJECT_TYPE_UNKNOWN };
    std::shared_ptr<const Side> last_side_;
};

// Goes through a command for the handles in it (luban.venus.coder's lists): those it gives, or those it takes.
template <bool Given, class Visit>
class Handles {
public:
    explicit Handles(Visit visit) : visit_(visit) {}
    template <class F> void in(F part) { if constexpr (!Given) part(); }
    template <class F> void out(F part) { if constexpr (Given) part(); }
    template <class F> void both(F) {}
    template <class... T> void operator()(T&... each) { (one(&each), ...); }
    void length(auto&...) {}
    template <class T> void one(T* p) { many(p, 1); }
    void maybe_one(auto* p) { one(p); }
    template <class T> void many(T* p, std::uint64_t n) {
        if constexpr (luban::venus::Handle<T>)
            for (std::uint64_t i = 0; p && i < n; ++i) visit_(p[i]);
    }
    void maybe_many(auto* p, std::uint64_t n, bool = true) { many(p, n); }
    void fixed(auto&) {}
    void bytes(const void*, std::uint64_t) {}
    void maybe_bytes(const void*, std::uint64_t) {}
    void text(const char*) {}
    void maybe_text(const char*) {}
    void texts(const char* const*, std::uint64_t) {}
    void never(const void*) {}
    void chosen(auto&, auto) {}

private:
    Visit visit_;
};

}  // namespace openhal::gpu
