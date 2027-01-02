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

// A device's queues, to which the connection gives something beside a program's rings: one at a time.
struct Queues {
    VkQueue first {};

    std::shared_ptr<std::mutex> giving(VkQueue queue) {
        const std::lock_guard lock(mutex_);
        auto& at = all_[queue];
        if (!at) at = std::make_shared<std::mutex>();
        return at;
    }

private:
    std::mutex                                     mutex_;
    std::map<VkQueue, std::shared_ptr<std::mutex>> all_;
};

// What the commands of an instance, a card or a device are carried out with.
// What a program is shown of a card's memory, learned when it is first asked for: a device has to be there, which takes long to make.
struct Learned {
    std::once_flag once;
    Types          types;
};

struct Side {
    luban::venus::Functions vk;
    VkInstance              instance {};
    VkPhysicalDevice        card {};
    std::shared_ptr<Learned> memory;    // a card's, and its devices'
    std::shared_ptr<const Side> of;    // a device's card, which answers what is asked of a card
    std::vector<std::shared_ptr<const Side>> cards;    // an instance's, those a program can use
    std::shared_ptr<Queues> queues;    // a device's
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
    std::shared_ptr<std::mutex> giving;          // of a queue two may give something to: held while one does
    std::uint64_t               pool { 0 };      // the number of what it goes with
};

// All of them, for all threads.
class Objects {
public:
    std::optional<Entry> find(std::uint64_t number) const {
        const std::shared_lock lock(mutex_);
        const auto at = all_.find(number);
        return at == all_.end() ? std::nullopt : std::optional(at->second);
    }
    // The number of one, by what the driver calls it; 0 where it has none.
    std::uint64_t number(std::uint64_t handle, VkObjectType type) const {
        const std::shared_lock lock(mutex_);
        const auto at = std::ranges::find_if(all_, [&](const auto& e) { return e.second.type == type && e.second.handle == handle; });
        return at == all_.end() ? 0 : at->first;
    }
    // Of a kind commands are not given to: its handle, or 0.
    std::uint64_t handle(std::uint64_t number, VkObjectType type) const {
        const std::shared_lock lock(mutex_);
        const auto at = all_.find(number);
        return at == all_.end() || at->second.type != type ? 0 : at->second.handle;
    }
    // `pool` is the number of what it goes with, or 0.
    void put(std::uint64_t number, Entry entry, std::uint64_t pool = 0) {
        std::optional<Entry> last;    // what it held goes after the lock
        const std::unique_lock lock(mutex_);
        last = take(number);
        entry.pool = pool;
        all_.emplace(number, std::move(entry));
        if (pool) pools_[pool].insert(number);
        ++changes_;
    }
    void remove(std::uint64_t number) {
        std::optional<Entry> last;
        const std::unique_lock lock(mutex_);
        last = take(number);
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
    // A number may be given again once what it named has gone: nothing of that stays.
    std::optional<Entry> take(std::uint64_t number) {
        const auto at = all_.find(number);
        if (at == all_.end()) return std::nullopt;
        std::optional<Entry> entry(std::move(at->second));
        all_.erase(at);
        if (const auto in = pools_.find(entry->pool); entry->pool && in != pools_.end()) in->second.erase(number);
        return entry;
    }
    void empty(std::uint64_t pool) {
        const auto in = pools_.find(pool);
        if (in == pools_.end()) return;
        for (const auto number : in->second) all_.erase(number);
        in->second.clear();
    }

    mutable std::shared_mutex                                    mutex_;
    std::unordered_map<std::uint64_t, Entry>                     all_;
    std::unordered_map<std::uint64_t, std::unordered_set<std::uint64_t>> pools_;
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
            if (last_type_ != Kind::type || !last_) return none<T>(number);
            if (known.size() == 1 && side != last_side_) side = last_side_;
            return handle_of<T>(handle_);
        }
        else {
            const auto handle = objects_.handle(number, Kind::type);
            return handle ? handle_of<T>(handle) : none<T>(number);
        }
    }
    template <class T> T fresh(std::uint64_t number) {
        yet.push_back(number);
        return {};
    }
    template <class T> std::uint64_t number_of(T handle) const {
        const auto at = std::ranges::find(made, bits_of(handle), &std::pair<std::uint64_t, std::uint64_t>::first);
        return at == made.end() ? 0 : at->second;
    }

    std::optional<std::pair<std::uint64_t, VkObjectType>> missing;    // a number that names nothing of the kind that was meant
    std::vector<std::uint64_t>                           known;    // the numbers of those it names
    std::vector<std::uint64_t>                           yet;      // and of those it is to make, in their order
    std::vector<std::pair<std::uint64_t, std::uint64_t>> made;     // which were made: handle and number
    std::shared_ptr<const Side>                          side;     // of the first

private:
    template <class T> T none(std::uint64_t number) {
        missing.emplace(number, luban::venus::Object<std::remove_const_t<T>>::type);
        return {};
    }

    Objects&                    objects_;
    std::uint64_t               last_ { 0 }, handle_ { 0 }, changes_ { 0 };
    VkObjectType                last_type_ { VK_OBJECT_TYPE_UNKNOWN };
    std::shared_ptr<const Side> last_side_;
};

}  // namespace openhal::gpu
