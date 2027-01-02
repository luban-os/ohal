// openhal.gpu.renderer: carries out a program's commands with the system's Vulkan.
//
// A command is what luban.venus lists: most are read, given to the driver's function of that name and answered, all by one
// piece of code. What is written out here is what must be otherwise: rings and replies, the objects commands are given to,
// and memory, where a program's own file takes the place of what the driver would have allocated.
//
// Nothing a program writes is trusted: bytes are copied out of shared memory before they are read, and a number has to name
// an object of the kind the command means. What the driver makes of a wrong use of Vulkan is the program's own loss: this
// process is its alone.
module;
#include <vulkan/vulkan_core.h>
export module openhal.gpu.renderer;

import std;
import luban.venus;
import openhal.gpu.loader;
import openhal.gpu;
import openhal.gpu.memory;
import openhal.gpu.objects;
import openhal.gpu.ring;
import openhal.gpu.timeline;

namespace venus = luban::venus;
namespace command = luban::venus::command;

export namespace openhal::gpu {

class Renderer : public std::enable_shared_from_this<Renderer> {
public:
    using Say  = std::function<void(const Message&)>;    // from any thread
    using Goes = std::function<bool()>;                  // whether the user is still there; asked now and then
    using Get  = PFN_vkVoidFunction (*)(VkInstance, const char*);

    // `get` is the system's vkGetInstanceProcAddr. The error says why no card can be used here.
    static std::expected<std::shared_ptr<Renderer>, std::string> open(Get get, Say say, Goes goes);
    ~Renderer();

    // Loads the drivers, which is most of what an instance takes, and keeps them. Once: who comes later waits until it is done.
    void prepare();

    Takes    describe() const;
    Memories memories;

    // What came over the connection: false when the conversation has to end, which has been said.
    bool commands(std::span<const std::byte> bytes);
    bool tell(const Tell& asked);
    // The memory of an object, which has a number of its own from now on; or why there is none to be lent.
    std::expected<std::shared_ptr<Shared>, std::string> lend(const Lend& asked);
    bool fence(const Fence& asked);
    // Says once why nothing more is carried out, and stops every ring.
    void end(std::string reason);
    void stop();

private:
    // Who carries out commands one after another: the connection, a ring, or a stream one of them has carried out.
    struct Stream {
        explicit Stream(Objects& objects) : named(objects) {}
        Named                         named;
        venus::Arena                  arena;
        std::shared_ptr<Ring>         ring;             // none for the connection
        std::shared_ptr<Shared>       reply_memory;     // where replies go, and how far they have come
        std::span<std::byte>          replies;
        std::size_t                   replied { 0 };
        std::vector<std::byte>        reply;
        bool                          within { false }; // in vkExecuteCommandStreamsMESA
        std::string                   fault;            // why the conversation has to end

        void wrong(std::string why) { if (fault.empty()) fault = std::move(why); }
    };
    using Reader = venus::Reader<Named>;
    using Entry_point = void (Renderer::*)(Stream&, Reader&, bool answered);

    explicit Renderer(Get get, Say say, Goes goes) : get_(get), say_(std::move(say)), goes_(std::move(goes)), connection_(objects_) {}

    // Carries out whole commands; `came` is told now and then how many bytes more they took.
    bool run(Stream& s, std::span<const std::byte> bytes, const std::function<void(std::size_t)>& came);
    template <class C> void one(Stream& s, Reader& in, bool answered);
    template <class C> void plainly(Stream& s, C& c);
    template <class C> void registered(Stream& s, C& c);
    template <class C> void to_queue(Stream& s, C& c);
    static const std::vector<Entry_point>& entries();

    std::shared_ptr<Side> side_of(VkInstance instance, VkPhysicalDevice card, VkDevice device) const;
    void                  completes(VkInstanceCreateInfo& info, VkApplicationInfo& app, std::vector<const char*>& names) const;
    bool                  usable(const Side& side, VkPhysicalDevice card) const;
    Types                 learned(const Side& card, VkDevice there) const;
    const Types&          types(const Side& card, VkDevice there = {}) const;
    std::vector<std::shared_ptr<const Side>> cards_of(const Side& instance) const;
    std::shared_ptr<Ring> ring(std::uint64_t number) const;

    // Rings and replies.
    void own(Stream& s, command::vkCreateRingMESA& c);
    void own(Stream& s, command::vkDestroyRingMESA& c);
    void own(Stream& s, command::vkNotifyRingMESA& c);
    void own(Stream& s, command::vkWriteRingExtraMESA& c);
    void own(Stream& s, command::vkSetReplyCommandStreamMESA& c);
    void own(Stream& s, command::vkSeekReplyCommandStreamMESA& c);
    void own(Stream& s, command::vkExecuteCommandStreamsMESA& c);
    void own(Stream& s, command::vkSubmitVirtqueueSeqnoMESA& c);
    void own(Stream& s, command::vkWaitVirtqueueSeqnoMESA& c);
    void own(Stream& s, command::vkWaitRingSeqnoMESA& c);
    // What commands are given to.
    void own(Stream& s, command::vkEnumerateInstanceVersion& c);
    void own(Stream& s, command::vkEnumerateInstanceExtensionProperties& c);
    void own(Stream& s, command::vkEnumerateDeviceExtensionProperties& c);
    void own(Stream& s, command::vkEnumerateInstanceLayerProperties& c);
    void own(Stream& s, command::vkCreateInstance& c);
    void own(Stream& s, command::vkEnumeratePhysicalDevices& c);
    void own(Stream& s, command::vkEnumeratePhysicalDeviceGroups& c);
    void own(Stream& s, command::vkCreateDevice& c);
    void own(Stream& s, command::vkResetDescriptorPool& c);
    // Queues, which a timeline may be bound to.
    void own(Stream& s, command::vkGetDeviceQueue2& c);
    void own(Stream& s, command::vkQueueSubmit& c);
    void own(Stream& s, command::vkQueueSubmit2& c);
    void own(Stream& s, command::vkQueueBindSparse& c);
    void own(Stream& s, command::vkQueueWaitIdle& c);
    void own(Stream& s, command::vkDeviceWaitIdle& c);
    // Fences and semaphores a program has the state of itself.
    void own(Stream& s, command::vkGetPhysicalDeviceExternalFenceProperties& c);
    void own(Stream& s, command::vkGetPhysicalDeviceExternalSemaphoreProperties& c);
    void own(Stream& s, command::vkCreateFence& c);
    void own(Stream& s, command::vkCreateSemaphore& c);
    void own(Stream& s, command::vkResetFenceResourceMESA& c);
    void own(Stream& s, command::vkWaitSemaphoreResourceMESA& c);
    void own(Stream& s, command::vkImportSemaphoreResourceMESA& c);
    void own(Stream& s, command::vkDestroyDevice& c);
    // Memory.
    void own(Stream& s, command::vkGetPhysicalDeviceMemoryProperties& c);
    void own(Stream& s, command::vkGetPhysicalDeviceMemoryProperties2& c);
    void own(Stream& s, command::vkAllocateMemory& c);
    void own(Stream& s, command::vkCreateBuffer& c);
    void own(Stream& s, command::vkCreateImage& c);
    void own(Stream& s, command::vkGetBufferMemoryRequirements& c);
    void own(Stream& s, command::vkGetBufferMemoryRequirements2& c);
    void own(Stream& s, command::vkGetImageMemoryRequirements& c);
    void own(Stream& s, command::vkGetImageMemoryRequirements2& c);
    void own(Stream& s, command::vkGetDeviceBufferMemoryRequirements& c);
    void own(Stream& s, command::vkGetDeviceImageMemoryRequirements& c);
    // Of the format's own: what is copied travels with the command.
    void own(Stream& s, command::vkCopyMemoryToImageMESA& c);
    void own(Stream& s, command::vkCopyImageToMemoryMESA& c);

    Get                     get_;
    Say                     say_;
    Goes                    goes_;
    std::uint32_t           version_ { VK_API_VERSION_1_0 };    // of the system's Vulkan
    venus::Functions        first_;                             // those that need no instance
    std::once_flag          prepared_;
    std::shared_ptr<Side>   kept_;                              // an instance of no program, which the drivers stay loaded for
    std::vector<VkExtensionProperties> there_;                  // those of an instance, for which the loader goes through all manifests
    Objects                 objects_;
    Stream                  connection_;
    mutable std::shared_mutex                               rings_mutex_;
    std::unordered_map<std::uint64_t, std::shared_ptr<Ring>> rings_;
    mutable std::mutex                                       timelines_mutex_;
    std::map<std::uint32_t, std::shared_ptr<Timeline>>       timelines_;
    std::atomic<bool>       ended_ { false };
};

}  // namespace openhal::gpu

module :private;

namespace openhal::gpu {

namespace {

constexpr const char* kImport = "VK_EXT_external_memory_host";    // how a driver takes a program's memory
constexpr const char* kPartly = "VK_KHR_portability_subset";      // a driver that is not whole says so, and it has to be asked for
// By these Mesa's driver in a machine knows what it can ask for here: that memory of the host's be mapped, which `lend` is for,
// and that a fence or a semaphore change hands, which commands of the format do. No file goes out with a command, and the driver
// here is not asked for any of them.
constexpr VkExtensionProperties kOfTheFormat[] {{"VK_KHR_external_memory_fd", 1}, {"VK_KHR_external_semaphore_fd", 1}, {"VK_KHR_external_fence_fd", 1}};
constexpr auto        kHost   = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
constexpr VkMemoryPropertyFlags kSeen = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;

bool has(const Side& side, VkPhysicalDevice card, std::string_view name) {
    std::uint32_t count = 0;
    side.vk.vkEnumerateDeviceExtensionProperties(card, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> there(count);
    side.vk.vkEnumerateDeviceExtensionProperties(card, nullptr, &count, there.data());
    return std::ranges::any_of(there, [&](const auto& e) { return name == e.extensionName; });
}

// The extensions every device made of a card is asked for; none where the driver takes no memory of a program.
std::vector<const char*> always(const Side& side, VkPhysicalDevice card) {
    if (!has(side, card, kImport)) return {};
    return has(side, card, kPartly) ? std::vector{kImport, kPartly} : std::vector{kImport};
}

// The family of queues that can do least, which a driver makes soonest.
std::uint32_t least_of(const Side& side, VkPhysicalDevice card) {
    std::uint32_t count = 0;
    side.vk.vkGetPhysicalDeviceQueueFamilyProperties(card, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    side.vk.vkGetPhysicalDeviceQueueFamilyProperties(card, &count, families.data());
    constexpr VkQueueFlags kCore = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT | VK_QUEUE_SPARSE_BINDING_BIT | VK_QUEUE_PROTECTED_BIT;
    const auto least = std::ranges::min_element(families, {}, [](const auto& f) { return std::pair{(f.queueFlags & ~kCore) != 0, std::popcount(f.queueFlags)}; });
    return static_cast<std::uint32_t>(least - families.begin());
}

// Fills the functions of a level `get` knows, by any of a command's names.
template <class Get>
void fill(venus::Functions& vk, Get get, std::initializer_list<venus::Level> levels) {
    static const auto names = [] {
        std::unordered_multimap<std::int32_t, const char*> by_number;
        for (const auto& n : venus::kNames) by_number.emplace(n.number, n.name);
        return by_number;
    }();
    vk.each([&](std::int32_t number, auto& function) {
        if (!std::ranges::contains(levels, venus::kLevel<std::remove_reference_t<decltype(function)>>)) return;
        const auto [begin, end] = names.equal_range(number);
        for (auto at = begin; at != end && !function; ++at)
            function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(get(at->second));
    });
}

// Of a chain a program wrote, which lies in the arena and may be changed: takes out the struct of a type.
template <class S, class Owner>
S* taken(Owner& owner, VkStructureType type) {
    auto* before = reinterpret_cast<VkBaseOutStructure*>(&owner);
    for (auto* at = before->pNext; at; before = at, at = at->pNext)
        if (at->sType == type) {
            before->pNext = at->pNext;
            return reinterpret_cast<S*>(at);
        }
    return nullptr;
}
template <class S, class Owner>
void put_in_front(S& s, Owner& owner) {
    s.pNext     = owner.pNext;
    owner.pNext = &s;
}
template <class T> T& changeable(const T* p) { return const_cast<T&>(*p); }

// Of a list a program has room for some of: how many it is given, and whether that is all.
template <class T>
VkResult listed(std::span<const T> all, std::uint32_t& count, T* into) {
    if (!into) {
        count = static_cast<std::uint32_t>(all.size());
        return VK_SUCCESS;
    }
    count = std::min(count, static_cast<std::uint32_t>(all.size()));
    std::ranges::copy(all.first(count), into);
    return count < all.size() ? VK_INCOMPLETE : VK_SUCCESS;
}

// Of the extensions the system has, those whose commands are known here: a program that is told of another would use it.
template <class List>
std::vector<VkExtensionProperties> known(List list) {
    std::uint32_t count = 0;
    list(&count, nullptr);
    std::vector<VkExtensionProperties> all(count);
    list(&count, all.data());
    all.resize(std::min<std::size_t>(all.size(), count));
    std::erase_if(all, [](VkExtensionProperties& e) {
        const auto at = std::ranges::find(venus::kExtensions, std::string_view(e.extensionName), [](const auto& k) { return std::string_view(k.name); });
        if (at == std::end(venus::kExtensions)) return true;
        e.specVersion = std::min(e.specVersion, at->version);
        return false;
    });
    return all;
}

template <class C> constexpr bool starts(std::string_view with) {
    if constexpr (requires { C::kName; }) return std::string_view(C::kName).starts_with(with);
    else return false;
}

}  // namespace

// ── the conversation ────────────────────────────────────────────────────────────────────────────────────────────────

std::expected<std::shared_ptr<Renderer>, std::string> Renderer::open(Get get, Say say, Goes goes) {
    std::shared_ptr<Renderer> made(new Renderer(get, std::move(say), std::move(goes)));
    fill(made->first_, [&](const char* name) { return get(nullptr, name); }, {venus::Level::none});
    if (made->first_.vkEnumerateInstanceVersion) made->first_.vkEnumerateInstanceVersion(&made->version_);
    if (!made->first_.vkCreateInstance || made->version_ < VK_API_VERSION_1_1)
        return std::unexpected("this system has no Vulkan 1.1");
    made->version_ = std::min(made->version_, venus::kRegistry | 0xfffu);
    return made;
}

Takes Renderer::describe() const {
    Takes takes{.format = venus::kFormat, .registry = venus::kRegistry};
    for (const auto& e : venus::kExtensions) takes.extensions.push_back(e.number);
    return takes;
}

void Renderer::end(std::string reason) {
    if (ended_.exchange(true)) return;
    say_(provider::Ended{std::move(reason)});
    stop();
}

void Renderer::stop() {
    const std::shared_lock lock(rings_mutex_);
    for (const auto& [number, ring] : rings_) ring->stop();
    const std::lock_guard also(timelines_mutex_);
    for (const auto& [number, timeline] : timelines_) timeline->leave();
}

bool Renderer::commands(std::span<const std::byte> bytes) { return run(connection_, bytes, [](std::size_t) {}); }

bool Renderer::tell(const Tell& asked) {
    const auto at = ring(asked.ring);
    if (at) at->tell(asked.position);
    else end("a ring that is not there is asked after");
    return at != nullptr;
}

bool Renderer::fence(const Fence& asked) {
    // The connection has carried out what came before this.
    if (!asked.timeline) return say_(Signalled{0, asked.number}), true;
    std::shared_ptr<Timeline> at;
    {
        const std::lock_guard lock(timelines_mutex_);
        if (const auto found = timelines_.find(asked.timeline); found != timelines_.end()) at = found->second;
    }
    if (!at) return end("a fence is asked of a timeline no queue is bound to"), false;
    at->fence([say = say_, asked] { say(Signalled{asked.timeline, asked.number}); });
    return true;
}

std::shared_ptr<Ring> Renderer::ring(std::uint64_t number) const {
    const std::shared_lock lock(rings_mutex_);
    const auto at = rings_.find(number);
    return at == rings_.end() ? nullptr : at->second;
}

// ── any command ─────────────────────────────────────────────────────────────────────────────────────────────────────

const std::vector<Renderer::Entry_point>& Renderer::entries() {
    static const auto all = []<class... C>(venus::Types<C...>) {
        std::vector<Entry_point> by_number(static_cast<std::size_t>(std::max({C::kNumber...})) + 1);
        ((by_number[static_cast<std::size_t>(C::kNumber)] = &Renderer::one<C>), ...);
        return by_number;
    }(command::All{});
    return all;
}

bool Renderer::run(Stream& s, std::span<const std::byte> bytes, const std::function<void(std::size_t)>& came) {
    const auto& all = entries();
    // How far it came is said when somebody may wait for it: every command would be too often.
    constexpr std::size_t kOften = 4096;
    std::size_t           unsaid = 0;
    while (!bytes.empty() && !ended_) {
        Reader in(bytes, s.arena, s.named);
        const auto [number, flags] = in.head();
        const auto entry = number >= 0 && static_cast<std::size_t>(number) < all.size() ? all[static_cast<std::size_t>(number)] : nullptr;
        if (!in.good() || !entry) s.wrong(std::format("no command {} is known", number));
        else (this->*entry)(s, in, flags & venus::kWantsReply);
        if (!s.fault.empty()) {
            end(s.fault);
            return false;
        }
        s.named.clear();
        s.arena.clear();
        const auto taken = bytes.size() - in.left();
        bytes = bytes.subspan(taken);
        unsaid += taken;
        if (bytes.empty() || unsaid >= kOften || flags & venus::kWantsReply) came(std::exchange(unsaid, 0));
    }
    return !ended_;
}

template <class C>
void Renderer::one(Stream& s, Reader& in, bool answered) {
    auto c = in.template command<C>();
    if (!in.good()) {
        std::string name = std::format("command {}", C::kNumber);
        if constexpr (requires { C::kName; }) name = C::kName;
        if (const auto& m = s.named.missing) return s.wrong(std::format("{} names {}, which is no object of the kind {}", name, m->first, static_cast<int>(m->second)));
        return s.wrong(name + " is not written as a command");
    }
    if constexpr (requires { own(s, c); }) own(s, c);
    else plainly(s, c);
    if (!s.fault.empty()) return;
    if (!answered) {
        // Nobody would hear of it: what waits for such a command later would wait for ever.
        if constexpr (requires { C::kName; c.ret; })
            if constexpr (std::is_same_v<decltype(c.ret), VkResult>)
                if (c.ret < 0) s.wrong(std::format("{} answers {}, and nobody asked", C::kName, static_cast<int>(c.ret)));
        return;
    }

    s.reply.clear();
    venus::Writer<Named, true>(s.reply, s.named).reply(c);
    if (s.reply.size() > s.replies.size() - s.replied) return s.wrong("there is no room for a reply");
    std::memcpy(s.replies.data() + s.replied, s.reply.data(), s.reply.size());
    s.replied += s.reply.size();
}

// The driver's function of the command's name, and the objects it made or ended.
template <class C>
void Renderer::plainly(Stream& s, C& c) {
    if constexpr (requires { C::call(s.named.side->vk, c); }) {
        // One that ends objects names them last: by their numbers they go first, so that no number stays for what is gone.
        if constexpr (starts<C>("vkDestroy") || starts<C>("vkFree")) {
            constexpr bool kList = std::is_same_v<C, command::vkFreeCommandBuffers> || std::is_same_v<C, command::vkFreeDescriptorSets>;
            bool last = false;    // whether the one named last is one, and not none
            auto look = [&](auto handle) { last = handle != decltype(handle){}; };
            venus::Handles<false, decltype(look)> through(look);
            C::each(through, c);
            // Those of a list come after the device and the pool.
            const auto& known = s.named.known;
            for (std::size_t i = kList ? 2 : known.size() - last; i < known.size(); ++i) objects_.remove(known[i]);
        }
        if (!C::call(s.named.side->vk, c)) return s.wrong(std::format("the driver has no {}", C::kName));
        registered(s, c);
    }
    else s.wrong(std::format("command {} is not carried out here", C::kNumber));
}

template <class C>
void Renderer::registered(Stream& s, C& c) {
    if (s.named.yet.empty()) return;
    std::uint64_t pool = 0;
    if constexpr (std::is_same_v<C, command::vkAllocateCommandBuffers> || std::is_same_v<C, command::vkAllocateDescriptorSets>)
        pool = s.named.known.size() > 1 ? s.named.known[1] : 0;
    std::size_t next = 0;
    auto keep = [&](auto handle) {
        const auto number = next < s.named.yet.size() ? s.named.yet[next] : 0;
        ++next;
        if (!number || handle == decltype(handle){}) return;
        using Kind = venus::Object<decltype(handle)>;
        Entry entry{.type = Kind::type, .handle = bits_of(handle)};
        if constexpr (Kind::dispatchable) entry.side = s.named.side;
        objects_.put(number, std::move(entry), pool);
        s.named.made.emplace_back(bits_of(handle), number);
    };
    venus::Handles<true, decltype(keep)> through(keep);
    C::each(through, c);
}

// ── rings and replies ───────────────────────────────────────────────────────────────────────────────────────────────

void Renderer::own(Stream& s, command::vkCreateRingMESA& c) {
    const auto& info = *c.pCreateInfo;
    if (s.ring) return s.wrong("a ring is made over the connection");
    if (info.offset > std::numeric_limits<std::uint32_t>::max()) return s.wrong("a ring outside its memory");
    Ring::Layout at{.memory = memories.find(info.resourceId),
                    .head = info.offset + info.headOffset, .tail = info.offset + info.tailOffset, .status = info.offset + info.statusOffset,
                    .buffer = info.offset + info.bufferOffset, .size = info.bufferSize,
                    .extra = info.offset + info.extraOffset, .extra_size = info.extraSize,
                    .idle = std::chrono::nanoseconds(std::min<std::uint64_t>(info.idleTimeout, 5'000'000))};
    if (const auto* watched = taken<venus::VkRingMonitorInfoMESA>(changeable(c.pCreateInfo), venus::Listed<venus::VkRingMonitorInfoMESA>::type))
        at.report = std::chrono::microseconds(std::clamp(watched->maxReportingPeriodMicroseconds, 1000u, 10'000'000u));
    if (auto why = Ring::wrong(at); !why.empty()) return s.wrong(std::move(why));
    auto made = std::make_shared<Ring>(c.ring, std::move(at));
    {
        // Each has a thread here, as whoever writes it has there.
        constexpr std::size_t  kRings = 1024;
        const std::unique_lock lock(rings_mutex_);
        if (rings_.size() >= kRings) return s.wrong("there are more rings than a program has");
        if (!rings_.try_emplace(c.ring, made).second) return s.wrong("a ring is made twice");
    }
    // The stream lives as long as the thread; what it waits for in the driver may last longer than the ring is wanted.
    auto stream  = std::make_shared<Stream>(objects_);
    stream->ring = made;
    made->start([self = shared_from_this(), stream](std::span<const std::byte> bytes, const std::function<void(std::size_t)>& came) {
        return self->run(*stream, bytes, came);
    }, say_);
}

void Renderer::own(Stream& s, command::vkDestroyRingMESA& c) {
    std::shared_ptr<Ring> last;
    if (s.ring) return s.wrong("a ring is ended over the connection");
    {
        const std::unique_lock lock(rings_mutex_);
        const auto at = rings_.find(c.ring);
        if (at == rings_.end()) return s.wrong("a ring that is not there is ended");
        last = std::move(at->second);
        rings_.erase(at);
    }
    last->stop();
}

void Renderer::own(Stream& s, command::vkNotifyRingMESA& c) {
    if (const auto at = ring(c.ring)) at->wake();
    else s.wrong("a ring that is not there is woken");
}

void Renderer::own(Stream& s, command::vkWriteRingExtraMESA& c) {
    const auto at = ring(c.ring);
    if (!at || !at->write_extra(c.offset, c.value)) s.wrong("a word outside a ring's extra ones is written");
}

void Renderer::own(Stream& s, command::vkSetReplyCommandStreamMESA& c) {
    s.reply_memory = memories.find(c.pStream->resourceId);
    const auto part = s.reply_memory ? s.reply_memory->part(c.pStream->offset, c.pStream->size) : std::nullopt;
    if (!part) return s.wrong("replies are to go to memory that is not there");
    s.replies = *part;
    s.replied = 0;
}

void Renderer::own(Stream& s, command::vkSeekReplyCommandStreamMESA& c) {
    if (c.position > s.replies.size()) return s.wrong("replies are to go beyond their memory");
    s.replied = c.position;
}

void Renderer::own(Stream& s, command::vkExecuteCommandStreamsMESA& c) {
    if (s.within) return s.wrong("a stream of commands has streams of its own");
    // The commands of a stream are read with an arena and names of their own: this command's are still in use. One stream is
    // carried out after another, so whatever depends on one before it finds it done.
    Stream inner(objects_);
    inner.within       = true;
    inner.ring         = s.ring;
    inner.reply_memory = s.reply_memory;
    inner.replies      = s.replies;
    inner.replied      = s.replied;
    for (std::uint32_t i = 0; i < c.streamCount && s.fault.empty(); ++i) {
        const auto& of     = c.pStreams[i];
        const auto  memory = memories.find(of.resourceId);
        const auto  part   = memory ? memory->part(of.offset, of.size) : std::nullopt;
        if (!part) return s.wrong("a stream of commands is in memory that is not there");
        if (c.pReplyPositions) {
            if (c.pReplyPositions[i] > inner.replies.size()) return s.wrong("replies are to go beyond their memory");
            inner.replied = c.pReplyPositions[i];
        }
        const std::vector<std::byte> bytes(part->begin(), part->end());
        if (!run(inner, bytes, [](std::size_t) {})) return s.wrong(inner.fault);
    }
    s.replied = inner.replied;
}

void Renderer::own(Stream& s, command::vkSubmitVirtqueueSeqnoMESA& c) {
    const auto at = ring(c.ring);
    if (s.ring || !at) return s.wrong("the connection says to a ring how far it has come");
    at->message(c.seqno);
}

void Renderer::own(Stream& s, command::vkWaitVirtqueueSeqnoMESA& c) {
    if (!s.ring) return s.wrong("the connection waits for itself");
    if (!s.ring->wait_message(c.seqno)) s.wrong("the ring was ended while it waited");
}

void Renderer::own(Stream& s, command::vkWaitRingSeqnoMESA& c) {
    const auto at = ring(c.ring);
    if (!at) return s.wrong("a ring that is not there is waited for");
    if (at == s.ring) return s.wrong("a ring waits for itself");
    // While the connection waits nothing is read from it, and a user that goes would not be noticed.
    if (!at->wait_head(static_cast<std::uint32_t>(c.seqno), s.ring ? Goes{} : goes_)) s.wrong("the ring that was waited for has ended");
}

// ── instances, cards and devices ────────────────────────────────────────────────────────────────────────────────────

void Renderer::own(Stream&, command::vkEnumerateInstanceVersion& c) {
    *c.pApiVersion = version_;
    c.ret          = VK_SUCCESS;
}

// Layers are the program's own affair: they lie between it and its driver, not here.
void Renderer::own(Stream&, command::vkEnumerateInstanceLayerProperties& c) { c.ret = listed<VkLayerProperties>({}, *c.pPropertyCount, c.pProperties); }

void Renderer::own(Stream& s, command::vkEnumerateInstanceExtensionProperties& c) {
    if (!first_.vkEnumerateInstanceExtensionProperties) return s.wrong("the system lists no extensions");
    prepare();
    const auto all = known([&](std::uint32_t* count, VkExtensionProperties* into) { listed<VkExtensionProperties>(there_, *count, into); });
    c.ret = listed<VkExtensionProperties>(all, *c.pPropertyCount, c.pProperties);
}

void Renderer::own(Stream& s, command::vkEnumerateDeviceExtensionProperties& c) {
    const auto& side = *s.named.side;
    auto        all  = known([&](auto... into) { return side.vk.vkEnumerateDeviceExtensionProperties(side.card, nullptr, into...); });
    all.append_range(kOfTheFormat);
    c.ret = listed<VkExtensionProperties>(all, *c.pPropertyCount, c.pProperties);
}

Renderer::~Renderer() {
    if (kept_) kept_->vk.vkDestroyInstance(kept_->instance, nullptr);
}

void Renderer::prepare() {
    std::call_once(prepared_, [&] {
        const auto finds_a_card = [&] {
            std::uint32_t count = 0;
            if (const auto list = first_.vkEnumerateInstanceExtensionProperties) {
                list(nullptr, &count, nullptr);
                there_.resize(count);
                list(nullptr, &count, there_.data());
            }
            VkInstanceCreateInfo     info{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
            VkApplicationInfo        app;
            std::vector<const char*> names;
            completes(info, app, names);
            VkInstance made{};
            if (first_.vkCreateInstance(&info, nullptr, &made) != VK_SUCCESS) return false;
            kept_ = side_of(made, {}, {});
            return !cards_of(*kept_).empty();
        };
        if (finds_a_card() || !take_all_drivers()) return;
        if (const auto before = std::exchange(kept_, nullptr)) before->vk.vkDestroyInstance(before->instance, nullptr);
        finds_a_card();
    });
}

// What every instance is asked for beside what a program asks.
void Renderer::completes(VkInstanceCreateInfo& info, VkApplicationInfo& app, std::vector<const char*>& names) const {
    // The newest version the system has: what a program is shown of it is its own driver's to say.
    app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO};
    if (info.pApplicationInfo) app = *info.pApplicationInfo;
    app.apiVersion         = version_;
    info.pApplicationInfo  = &app;
    info.enabledLayerCount = 0;

    names.assign(info.ppEnabledExtensionNames, info.ppEnabledExtensionNames + info.enabledExtensionCount);
    // A driver that is not whole, as Vulkan over Metal is not, is listed only when it is asked for.
    constexpr const char* kPortable = "VK_KHR_portability_enumeration";
    if (std::ranges::any_of(there_, [&](const auto& e) { return std::string_view(e.extensionName) == kPortable; })) {
        if (std::ranges::none_of(names, [&](std::string_view n) { return n == kPortable; })) names.push_back(kPortable);
        info.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
    }
    info.enabledExtensionCount   = static_cast<std::uint32_t>(names.size());
    info.ppEnabledExtensionNames = names.data();
}

void Renderer::own(Stream& s, command::vkCreateInstance& c) {
    prepare();
    VkApplicationInfo        app;
    std::vector<const char*> names;
    completes(changeable(c.pCreateInfo), app, names);
    command::vkCreateInstance::call(first_, c);
    if (c.ret != VK_SUCCESS || s.named.yet.empty()) return;
    auto side   = side_of(*c.pInstance, {}, {});
    side->cards = cards_of(*side);
    objects_.put(s.named.yet[0], {.type = VK_OBJECT_TYPE_INSTANCE, .handle = bits_of(*c.pInstance), .side = std::move(side)});
    s.named.made.emplace_back(bits_of(*c.pInstance), s.named.yet[0]);
}

std::shared_ptr<Side> Renderer::side_of(VkInstance instance, VkPhysicalDevice card, VkDevice device) const {
    auto side      = std::make_shared<Side>();
    side->instance = instance;
    side->card     = card;
    const auto of_instance = [&](const char* name) { return get_(instance, name); };
    if (device) {
        const auto get = reinterpret_cast<PFN_vkGetDeviceProcAddr>(get_(instance, "vkGetDeviceProcAddr"));
        fill(side->vk, [&](const char* name) { return get(device, name); }, {venus::Level::device});
    }
    else fill(side->vk, of_instance, {venus::Level::instance});
    return side;
}

// What a driver takes a program's memory in.
VkDeviceSize unit_of(const Side& side, VkPhysicalDevice card) {
    VkPhysicalDeviceExternalMemoryHostPropertiesEXT limits{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};
    VkPhysicalDeviceProperties2 more{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &limits};
    side.vk.vkGetPhysicalDeviceProperties2(card, &more);
    return std::max<VkDeviceSize>(limits.minImportedHostPointerAlignment, 4096);
}

// Whether a program can use a card: its driver takes a program's memory, in no larger pieces than the program was told to give.
bool Renderer::usable(const Side& side, VkPhysicalDevice card) const {
    VkPhysicalDeviceProperties about{};
    side.vk.vkGetPhysicalDeviceProperties(card, &about);
    return about.apiVersion >= VK_API_VERSION_1_1 && !always(side, card).empty() && unit_of(side, card) <= Shared::unit();
}

// What a program is shown of a card's memory (openhal §11.4).
const Types& Renderer::types(const Side& card, VkDevice there) const {
    std::call_once(card.memory->once, [&] { card.memory->types = learned(card, there); });
    return card.memory->types;
}

Types Renderer::learned(const Side& side, VkDevice there) const {
    const auto card   = side.card;
    auto       device = there;
    // Which types take a program's memory is a question to a device: the program's, or one that is made for it alone.
    if (!device) {
        auto                           names    = always(side, card);
        const float                    priority = 1;
        VkPhysicalDeviceMaintenance9FeaturesKHR without{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_9_FEATURES_KHR, .maintenance9 = VK_TRUE};
        VkDeviceQueueCreateInfo        queue{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = least_of(side, card), .queueCount = 1, .pQueuePriorities = &priority};
        VkDeviceCreateInfo             info{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue};
        // Its queues are most of what a device takes, and where a driver allows it this one has none.
        if (has(side, card, VK_KHR_MAINTENANCE_9_EXTENSION_NAME)) {
            names.push_back(VK_KHR_MAINTENANCE_9_EXTENSION_NAME);
            info.pNext = &without, info.queueCreateInfoCount = 0, info.pQueueCreateInfos = nullptr;
        }
        info.enabledExtensionCount   = static_cast<std::uint32_t>(names.size());
        info.ppEnabledExtensionNames = names.data();
        if (side.vk.vkCreateDevice(card, &info, nullptr, &device) != VK_SUCCESS) device = {};
    }
    Types types;
    types.unit = unit_of(side, card);
    std::vector<std::byte> room(2 * types.unit);
    void*                  page  = room.data();
    std::size_t            space = room.size();
    std::align(types.unit, types.unit, page, space);
    VkMemoryHostPointerPropertiesEXT pointer{.sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
    if (device) {
        const auto get_device = reinterpret_cast<PFN_vkGetDeviceProcAddr>(get_(side.instance, "vkGetDeviceProcAddr"));
        const auto takes      = reinterpret_cast<PFN_vkGetMemoryHostPointerPropertiesEXT>(get_device(device, "vkGetMemoryHostPointerPropertiesEXT"));
        if (!takes || takes(device, kHost, page, &pointer) != VK_SUCCESS) pointer.memoryTypeBits = 0;
        if (!there) reinterpret_cast<PFN_vkDestroyDevice>(get_device(device, "vkDestroyDevice"))(device, nullptr);
    }

    VkPhysicalDeviceMemoryProperties real{};
    side.vk.vkGetPhysicalDeviceMemoryProperties(card, &real);
    types.shown.memoryHeapCount = real.memoryHeapCount;
    std::ranges::copy(real.memoryHeaps, types.shown.memoryHeaps);
    const auto show = [&](std::uint32_t type, VkMemoryPropertyFlags flags, bool shared) {
        auto& n = types.shown.memoryTypeCount;
        if (n == VK_MAX_MEMORY_TYPES) return;
        types.shown.memoryTypes[n] = {flags, real.memoryTypes[type].heapIndex};
        types.real[n]              = type;
        types.shared |= shared ? 1u << n : 0;
        ++n;
    };
    for (std::uint32_t i = 0; i < real.memoryTypeCount; ++i) {
        const auto flags  = real.memoryTypes[i].propertyFlags;
        const auto unseen = flags & ~kSeen;
        if (!(flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) show(i, flags, false);
        else if (pointer.memoryTypeBits >> i & 1) {
            // The card's own memory, where the host sees all of it: once as the driver allocates it, for what no program maps.
            if (flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) show(i, unseen, false);
            show(i, flags, true);
        }
        // Of the card's memory the host sees through a window the program is shown the memory without the window, once.
        else if (std::ranges::none_of(std::span(real.memoryTypes).first(real.memoryTypeCount), [&](const VkMemoryType& t) {
                     return t.heapIndex == real.memoryTypes[i].heapIndex && t.propertyFlags == unseen;
                 }))
            show(i, unseen, false);
    }
    return types;
}

std::vector<std::shared_ptr<const Side>> Renderer::cards_of(const Side& instance) const {
    std::uint32_t count = 0;
    instance.vk.vkEnumeratePhysicalDevices(instance.instance, &count, nullptr);
    std::vector<VkPhysicalDevice> cards(count);
    instance.vk.vkEnumeratePhysicalDevices(instance.instance, &count, cards.data());
    std::vector<std::shared_ptr<const Side>> out;
    for (const auto card : std::span(cards).first(count))
        if (usable(instance, card)) {
            auto side    = std::make_shared<Side>(instance);
            side->card   = card;
            side->memory = std::make_shared<Learned>();
            out.push_back(std::move(side));
        }
    return out;
}

void Renderer::own(Stream& s, command::vkEnumeratePhysicalDevices& c) {
    const auto& cards = s.named.side->cards;
    std::vector<VkPhysicalDevice> handles;
    for (const auto& card : cards) handles.push_back(card->card);
    c.ret = listed<VkPhysicalDevice>(handles, *c.pPhysicalDeviceCount, c.pPhysicalDevices);
    for (std::uint32_t i = 0; c.pPhysicalDevices && i < *c.pPhysicalDeviceCount && i < s.named.yet.size(); ++i) {
        objects_.put(s.named.yet[i], {.type = VK_OBJECT_TYPE_PHYSICAL_DEVICE, .handle = bits_of(handles[i]), .side = cards[i]});
        s.named.made.emplace_back(bits_of(handles[i]), s.named.yet[i]);
    }
}

// Each card is a group of its own, in which it has the number it was given when the cards were asked for.
void Renderer::own(Stream& s, command::vkEnumeratePhysicalDeviceGroups& c) {
    const auto& cards = s.named.side->cards;
    if (!c.pPhysicalDeviceGroupProperties) *c.pPhysicalDeviceGroupCount = static_cast<std::uint32_t>(cards.size());
    else {
        const auto n = std::min(*c.pPhysicalDeviceGroupCount, static_cast<std::uint32_t>(cards.size()));
        for (std::uint32_t i = 0; i < n; ++i) {
            c.pPhysicalDeviceGroupProperties[i].physicalDeviceCount = 1;
            c.pPhysicalDeviceGroupProperties[i].physicalDevices[0]  = cards[i]->card;
            c.pPhysicalDeviceGroupProperties[i].subsetAllocation    = VK_FALSE;
            const auto handle = bits_of(cards[i]->card);
            s.named.made.emplace_back(handle, objects_.number(handle, VK_OBJECT_TYPE_PHYSICAL_DEVICE));
        }
        *c.pPhysicalDeviceGroupCount = n;
    }
    c.ret = c.pPhysicalDeviceGroupProperties && *c.pPhysicalDeviceGroupCount < cards.size() ? VK_INCOMPLETE : VK_SUCCESS;
}

void Renderer::own(Stream& s, command::vkCreateDevice& c) {
    const auto card = s.named.side;
    auto&      info = changeable(c.pCreateInfo);
    std::vector<const char*> names(info.ppEnabledExtensionNames, info.ppEnabledExtensionNames + info.enabledExtensionCount);
    std::erase_if(names, [](std::string_view name) { return std::ranges::any_of(kOfTheFormat, [&](const auto& e) { return name == e.extensionName; }); });
    names.append_range(always(*card, card->card));
    info.enabledExtensionCount   = static_cast<std::uint32_t>(names.size());
    info.ppEnabledExtensionNames = names.data();
    info.enabledLayerCount       = 0;
    command::vkCreateDevice::call(card->vk, c);
    if (c.ret != VK_SUCCESS || s.named.yet.empty()) return;
    auto side    = side_of(card->instance, card->card, *c.pDevice);
    side->memory = card->memory;
    side->of     = card;
    types(*card, *c.pDevice);    // while there is a device to ask
    side->queues = std::make_shared<Queues>();
    if (info.queueCreateInfoCount) {
        const auto&              first = info.pQueueCreateInfos[0];
        const VkDeviceQueueInfo2 which{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_INFO_2, .flags = first.flags, .queueFamilyIndex = first.queueFamilyIndex};
        side->vk.vkGetDeviceQueue2(*c.pDevice, &which, &side->queues->first);
    }
    objects_.put(s.named.yet[0], {.type = VK_OBJECT_TYPE_DEVICE, .handle = bits_of(*c.pDevice), .side = std::move(side)});
    s.named.made.emplace_back(bits_of(*c.pDevice), s.named.yet[0]);
}

void Renderer::own(Stream& s, command::vkResetDescriptorPool& c) {
    if (s.named.known.size() > 1) objects_.reset(s.named.known[1]);
    plainly(s, c);
}

// ── queues ──────────────────────────────────────────────────────────────────────────────────────────────────────────

void Renderer::own(Stream& s, command::vkGetDeviceQueue2& c) {
    const auto* bound = taken<venus::VkDeviceQueueTimelineInfoMESA>(changeable(c.pQueueInfo), venus::Listed<venus::VkDeviceQueueTimelineInfoMESA>::type);
    plainly(s, c);
    if (!bound || !*c.pQueue || s.named.yet.empty()) return;
    constexpr std::uint32_t kMost = 64;    // as many as the format has numbers for
    if (!bound->ringIdx || bound->ringIdx >= kMost) return s.wrong("a queue is bound to a timeline that is none");
    auto timeline = std::make_shared<Timeline>(s.named.side, c.device, *c.pQueue);
    objects_.put(s.named.yet[0], {.type = VK_OBJECT_TYPE_QUEUE, .handle = bits_of(*c.pQueue), .side = s.named.side, .giving = timeline->giving});
    {
        const std::lock_guard lock(timelines_mutex_);
        std::swap(timelines_[bound->ringIdx], timeline);
    }
    if (timeline) timeline->leave();    // the one before
}

template <class C>
void Renderer::to_queue(Stream& s, C& c) {
    const auto entry = s.named.known.empty() ? std::nullopt : objects_.find(s.named.known.front());
    if (!entry || !entry->giving) return plainly(s, c);
    const std::lock_guard one(*entry->giving);
    plainly(s, c);
}

void Renderer::own(Stream& s, command::vkQueueSubmit& c) { to_queue(s, c); }
void Renderer::own(Stream& s, command::vkQueueSubmit2& c) { to_queue(s, c); }
void Renderer::own(Stream& s, command::vkQueueBindSparse& c) { to_queue(s, c); }
void Renderer::own(Stream& s, command::vkQueueWaitIdle& c) { to_queue(s, c); }

// Waiting for a device is waiting for each of its queues.
void Renderer::own(Stream& s, command::vkDeviceWaitIdle& c) {
    std::vector<std::shared_ptr<Timeline>> all;
    {
        const std::lock_guard lock(timelines_mutex_);
        for (const auto& [number, timeline] : timelines_)
            if (timeline->device() == c.device) all.push_back(timeline);
    }
    std::vector<std::unique_lock<std::mutex>> held;
    for (const auto& timeline : all) held.emplace_back(*timeline->giving);
    plainly(s, c);
}

// What was asked of its queues is told first: a fence is the device's.
void Renderer::own(Stream& s, command::vkDestroyDevice& c) {
    std::vector<std::shared_ptr<Timeline>> last;
    {
        const std::lock_guard lock(timelines_mutex_);
        std::erase_if(timelines_, [&](auto& entry) {
            if (entry.second->device() != c.device) return false;
            last.push_back(std::move(entry.second));
            return true;
        });
    }
    for (const auto& timeline : last) timeline->finish();
    plainly(s, c);
}

// ── fences and semaphores that change hands ─────────────────────────────────────────────────────────────────────────

// A program in a machine that gives a fence's or a semaphore's state to somebody there has waited for it already (`Fence`),
// and has it taken back here; and one that was given a state there has it put in here. Vulkan's own means do both, whatever
// the system: a queue given nothing but a semaphore.

void Renderer::own(Stream&, command::vkGetPhysicalDeviceExternalFenceProperties& c) {
    auto&      p  = *c.pExternalFenceProperties;
    const bool it = c.pExternalFenceInfo->handleType == VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT;
    p.exportFromImportedHandleTypes = 0;
    p.compatibleHandleTypes         = c.pExternalFenceInfo->handleType;
    p.externalFenceFeatures         = it ? VK_EXTERNAL_FENCE_FEATURE_EXPORTABLE_BIT | VK_EXTERNAL_FENCE_FEATURE_IMPORTABLE_BIT : 0;
}

void Renderer::own(Stream&, command::vkGetPhysicalDeviceExternalSemaphoreProperties& c) {
    auto&      p  = *c.pExternalSemaphoreProperties;
    const bool it = c.pExternalSemaphoreInfo->handleType == VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
    p.exportFromImportedHandleTypes = 0;
    p.compatibleHandleTypes         = c.pExternalSemaphoreInfo->handleType;
    p.externalSemaphoreFeatures     = it ? VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT | VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT : 0;
}

void Renderer::own(Stream& s, command::vkCreateFence& c) {
    taken<VkExportFenceCreateInfo>(changeable(c.pCreateInfo), VK_STRUCTURE_TYPE_EXPORT_FENCE_CREATE_INFO);
    plainly(s, c);
}
void Renderer::own(Stream& s, command::vkCreateSemaphore& c) {
    taken<VkExportSemaphoreCreateInfo>(changeable(c.pCreateInfo), VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO);
    plainly(s, c);
}

void Renderer::own(Stream& s, command::vkResetFenceResourceMESA& c) {
    const auto& vk = s.named.side->vk;
    if (vk.vkWaitForFences(c.device, 1, &c.fence, VK_TRUE, std::numeric_limits<std::uint64_t>::max()) == VK_SUCCESS) vk.vkResetFences(c.device, 1, &c.fence);
}

namespace {

// Has the first queue do nothing but wait for a semaphore, or signal it; when it is waited for, that is over when this returns.
void only(const Side& side, VkDevice device, const VkSemaphore* wait, const VkSemaphore* signal) {
    const auto  queue = side.queues->first;
    const auto& vk    = side.vk;
    if (!queue) return;
    constexpr VkPipelineStageFlags kAll = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    const VkSubmitInfo      what{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = wait ? 1u : 0u, .pWaitSemaphores = wait, .pWaitDstStageMask = &kAll,
                                 .signalSemaphoreCount = signal ? 1u : 0u, .pSignalSemaphores = signal};
    const VkFenceCreateInfo info{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence                 done{};
    if (wait && vk.vkCreateFence(device, &info, nullptr, &done) != VK_SUCCESS) return;
    VkResult given = VK_SUCCESS;
    {
        const auto            one = side.queues->giving(queue);
        const std::lock_guard lock(*one);
        given = vk.vkQueueSubmit(queue, 1, &what, done);
    }
    if (done && given == VK_SUCCESS) vk.vkWaitForFences(device, 1, &done, VK_TRUE, std::numeric_limits<std::uint64_t>::max());
    if (done) vk.vkDestroyFence(device, done, nullptr);
}

}  // namespace

void Renderer::own(Stream& s, command::vkWaitSemaphoreResourceMESA& c) { only(*s.named.side, c.device, &c.semaphore, nullptr); }

void Renderer::own(Stream& s, command::vkImportSemaphoreResourceMESA& c) {
    const auto& info = *c.pImportSemaphoreResourceInfo;
    if (info.resourceId) return s.wrong("a semaphore's state is to come from memory");
    only(*s.named.side, c.device, nullptr, &info.semaphore);
}

// ── memory ──────────────────────────────────────────────────────────────────────────────────────────────────────────

void Renderer::own(Stream& s, command::vkGetPhysicalDeviceMemoryProperties& c) { *c.pMemoryProperties = types(*s.named.side).shown; }

void Renderer::own(Stream& s, command::vkGetPhysicalDeviceMemoryProperties2& c) {
    plainly(s, c);
    c.pMemoryProperties->memoryProperties = types(*s.named.side).shown;
}

std::expected<std::shared_ptr<Shared>, std::string> Renderer::lend(const Lend& asked) {
    const auto entry = objects_.find(asked.object);
    if (!asked.memory || memories.holds(asked.memory) || !entry || entry->type != VK_OBJECT_TYPE_DEVICE_MEMORY || !entry->memory || !entry->memory->file())
        return std::unexpected(std::format("object {} has no memory of the provider's that the host sees", asked.object));
    memories.put(asked.memory, entry->memory);
    return entry->memory;
}

// Memory the host sees is the program's file, or else one made here that the program may have lent.
void Renderer::own(Stream& s, command::vkAllocateMemory& c) {
    auto&       info  = changeable(c.pAllocateInfo);
    const auto& types = s.named.side->memory->types;
    if (info.memoryTypeIndex >= types.shown.memoryTypeCount) return s.wrong("memory of a type that is not shown");
    const bool shared    = types.shared >> info.memoryTypeIndex & 1;
    info.memoryTypeIndex = types.real[info.memoryTypeIndex];
    taken<VkExportMemoryAllocateInfo>(info, VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO);

    // The driver takes whole units, and no more than there is; a file made here is of whole pages besides.
    const auto                       unit = std::max<std::uint64_t>(types.unit, Shared::unit());
    const auto                       size = (info.allocationSize + types.unit - 1) / types.unit * types.unit;
    std::shared_ptr<Shared>          memory;
    VkImportMemoryHostPointerInfoEXT host{.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT, .handleType = kHost};
    if (const auto* from = taken<venus::VkImportMemoryResourceInfoMESA>(info, venus::Listed<venus::VkImportMemoryResourceInfoMESA>::type)) {
        memory = memories.find(from->resourceId);
        if (!shared || !memory || size < info.allocationSize || size > memory->bytes().size()) {
            c.ret = VK_ERROR_INVALID_EXTERNAL_HANDLE;
            return;
        }
    }
    else if (shared) {
        const auto bytes = (size + unit - 1) / unit * unit;
        auto       made  = size < info.allocationSize || bytes < size ? std::unexpected(std::string()) : Shared::make(bytes);
        if (!made) {
            c.ret = VK_ERROR_OUT_OF_HOST_MEMORY;
            return;
        }
        memory = *std::move(made);
    }
    if (memory) {
        info.allocationSize = size;
        host.pHostPointer   = memory->bytes().data();
        put_in_front(host, info);
    }
    plainly(s, c);
    if (memory && c.ret == VK_SUCCESS && !s.named.yet.empty())
        objects_.put(s.named.yet[0], {.type = VK_OBJECT_TYPE_DEVICE_MEMORY, .handle = bits_of(*c.pMemory), .memory = std::move(memory)});
}

namespace {

// Says to the driver that a buffer or an image may lie in a program's memory, where it can. False where it cannot.
struct May_be_shared {
    VkExternalMemoryBufferCreateInfo buffer{.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = kHost};
    VkExternalMemoryImageCreateInfo  image{.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, .handleTypes = kHost};

    bool operator()(const Side& card, VkBufferCreateInfo& info) {
        taken<VkExternalMemoryBufferCreateInfo>(info, VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO);
        const VkPhysicalDeviceExternalBufferInfo asked{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO, .flags = info.flags,
                                                       .usage = info.usage, .handleType = kHost};
        VkExternalBufferProperties answer{.sType = VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES};
        card.vk.vkGetPhysicalDeviceExternalBufferProperties(card.card, &asked, &answer);
        if (!(answer.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT)) return false;
        put_in_front(buffer, info);
        return true;
    }
    // Only an image whose rows lie one after another: what a driver arranges as it likes is its own to allocate.
    bool operator()(const Side& card, VkImageCreateInfo& info) {
        taken<VkExternalMemoryImageCreateInfo>(info, VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO);
        if (info.tiling != VK_IMAGE_TILING_LINEAR) return false;
        const VkPhysicalDeviceExternalImageFormatInfo from{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO, .handleType = kHost};
        const VkPhysicalDeviceImageFormatInfo2 asked{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2, .pNext = &from, .format = info.format,
                                                     .type = info.imageType, .tiling = info.tiling, .usage = info.usage, .flags = info.flags};
        VkExternalImageFormatProperties outside{.sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
        VkImageFormatProperties2        answer{.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, .pNext = &outside};
        const bool can = card.vk.vkGetPhysicalDeviceImageFormatProperties2(card.card, &asked, &answer) == VK_SUCCESS
                         && outside.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT;
        if (can && info.initialLayout == VK_IMAGE_LAYOUT_UNDEFINED) put_in_front(image, info);
        return true;    // Vulkan promises a program that it can map such an image
    }
};

}  // namespace

void Renderer::own(Stream& s, command::vkCreateBuffer& c) {
    May_be_shared may;
    const bool    shares = may(*s.named.side->of, changeable(c.pCreateInfo));
    plainly(s, c);
    if (c.ret == VK_SUCCESS && !shares && !s.named.yet.empty())
        objects_.put(s.named.yet[0], {.type = VK_OBJECT_TYPE_BUFFER, .handle = bits_of(*c.pBuffer), .shares = false});
}

void Renderer::own(Stream& s, command::vkCreateImage& c) {
    May_be_shared may;
    const bool    shares = may(*s.named.side->of, changeable(c.pCreateInfo));
    plainly(s, c);
    if (c.ret == VK_SUCCESS && !shares && !s.named.yet.empty())
        objects_.put(s.named.yet[0], {.type = VK_OBJECT_TYPE_IMAGE, .handle = bits_of(*c.pImage), .shares = false});
}

namespace {

void shown(const Named& named, const Objects& objects, VkMemoryRequirements& needs) {
    const auto entry     = objects.find(named.known.back());
    needs.memoryTypeBits = named.side->memory->types.of(needs.memoryTypeBits, entry && entry->shares);
}

}  // namespace

void Renderer::own(Stream& s, command::vkGetBufferMemoryRequirements& c) { plainly(s, c); shown(s.named, objects_, *c.pMemoryRequirements); }
void Renderer::own(Stream& s, command::vkGetBufferMemoryRequirements2& c) { plainly(s, c); shown(s.named, objects_, c.pMemoryRequirements->memoryRequirements); }
void Renderer::own(Stream& s, command::vkGetImageMemoryRequirements& c) { plainly(s, c); shown(s.named, objects_, *c.pMemoryRequirements); }
void Renderer::own(Stream& s, command::vkGetImageMemoryRequirements2& c) { plainly(s, c); shown(s.named, objects_, c.pMemoryRequirements->memoryRequirements); }

void Renderer::own(Stream& s, command::vkGetDeviceBufferMemoryRequirements& c) {
    May_be_shared may;
    const bool    shares = may(*s.named.side->of, changeable(c.pInfo->pCreateInfo));
    plainly(s, c);
    auto& needs = c.pMemoryRequirements->memoryRequirements;
    needs.memoryTypeBits = s.named.side->memory->types.of(needs.memoryTypeBits, shares);
}

void Renderer::own(Stream& s, command::vkGetDeviceImageMemoryRequirements& c) {
    May_be_shared may;
    const bool    shares = may(*s.named.side->of, changeable(c.pInfo->pCreateInfo));
    plainly(s, c);
    auto& needs = c.pMemoryRequirements->memoryRequirements;
    needs.memoryTypeBits = s.named.side->memory->types.of(needs.memoryTypeBits, shares);
}

// ── copies between a program's memory and an image ──────────────────────────────────────────────────────────────────

namespace {

// A function of the device's by its name in Vulkan 1.4, or as the extension called it.
template <class F, class Get>
F function_of(Get get, const Side& side, VkDevice device, const char* name, const char* before) {
    const auto of = reinterpret_cast<PFN_vkGetDeviceProcAddr>(get(side.instance, "vkGetDeviceProcAddr"));
    const auto at = of(device, name);
    return reinterpret_cast<F>(at ? at : of(device, before));
}

}  // namespace

void Renderer::own(Stream& s, command::vkCopyMemoryToImageMESA& c) {
    const auto copy = function_of<PFN_vkCopyMemoryToImage>(get_, *s.named.side, c.device, "vkCopyMemoryToImage", "vkCopyMemoryToImageEXT");
    if (!copy) return s.wrong("the driver copies no memory to an image");
    const auto&                      info = *c.pCopyMemoryToImageInfo;
    std::vector<VkMemoryToImageCopy> regions;
    for (const auto& r : std::span(info.pRegions, info.regionCount))
        regions.push_back({VK_STRUCTURE_TYPE_MEMORY_TO_IMAGE_COPY, nullptr, r.pData, r.memoryRowLength, r.memoryImageHeight, r.imageSubresource, r.imageOffset, r.imageExtent});
    const VkCopyMemoryToImageInfo what{VK_STRUCTURE_TYPE_COPY_MEMORY_TO_IMAGE_INFO, nullptr, info.flags, info.dstImage, info.dstImageLayout,
                                       static_cast<std::uint32_t>(regions.size()), regions.data()};
    c.ret = copy(c.device, &what);
}

void Renderer::own(Stream& s, command::vkCopyImageToMemoryMESA& c) {
    const auto copy = function_of<PFN_vkCopyImageToMemory>(get_, *s.named.side, c.device, "vkCopyImageToMemory", "vkCopyImageToMemoryEXT");
    if (!copy) return s.wrong("the driver copies no image to memory");
    const auto&               info = *c.pCopyImageToMemoryInfo;
    const VkImageToMemoryCopy region{VK_STRUCTURE_TYPE_IMAGE_TO_MEMORY_COPY, nullptr, c.pData, info.memoryRowLength, info.memoryImageHeight,
                                     info.imageSubresource, info.imageOffset, info.imageExtent};
    const VkCopyImageToMemoryInfo what{VK_STRUCTURE_TYPE_COPY_IMAGE_TO_MEMORY_INFO, nullptr, info.flags, info.srcImage, info.srcImageLayout, 1, &region};
    c.ret = copy(c.device, &what);
}

}  // namespace openhal::gpu
