// openhal.gpu.provider against this system's Vulkan, with the program's side played here: the conversation openhal's check
// holds, a card's memory shared with a program, and what is not trusted. Without a card, a software driver is one
// (VK_DRIVER_FILES); a system without either skips what needs it.
#include <vulkan/vulkan_core.h>
import std;
import luban.venus;
import mcpplibs.mtest;
import openhal.conformance;
import openhal.conformance.gpu;
import openhal.gpu;
import openhal.gpu.provider;
import openhal.provider;
import openkal.conn;
import openkal.event;
import openkal.fs;
import openkal.map;
import openkal.types;

using namespace mcpplibs::mtest;
using namespace openhal::gpu;
namespace venus = luban::venus;
namespace command = luban::venus::command;
namespace provider = openhal::provider;

namespace {

// A program and the provider it is served by, on a thread of this process.
struct User {
    kal_conn                          mine{}, theirs{};
    kal_event                         queue{};
    kal_file                          file{};
    std::vector<std::span<std::byte>> mapped;
    std::thread                       provider;

    User() {
        if (kal_conn_pair(kal::conn::messages_with_handles.bits, &mine, &theirs) != kal_ok || kal_event_open(&queue) != kal_ok) return;
        provider = std::thread([this] {
            serve(theirs.h);
            kal::conn::close(theirs);
        });
    }
    ~User() {
        kal::conn::close(mine);
        if (provider.joinable()) provider.join();
        for (const auto m : mapped) kal_map_release(m.data(), m.size());
    }

    std::span<std::byte> memory(std::uint64_t bytes) {
        void*      region = nullptr;
        const auto how    = (kal::fs::open::anonymous | kal::fs::open::read | kal::fs::open::write).bits;
        if (kal_fs_open(kal_dir{}, nullptr, 0, how, &file) != kal_ok || kal_fs_truncate(file, bytes) != kal_ok
            || kal_map_file(file, 0, bytes, (kal::map::write | kal::map::shared).bits, &region) != kal_ok)
            return {};
        return mapped.emplace_back(static_cast<std::byte*>(region), static_cast<std::size_t>(bytes));
    }
    void send(const Message& message) {
        auto              bytes = encode(message);
        kal_handle        handle{kal::kind::file, file.h};
        const kal_message out{sizeof(kal_message), bytes.data(), bytes.size(), &handle, static_cast<kal_uintptr>(handles_of(message))};
        kal_uintptr       sent = 0;
        kal_conn_send(mine, &out, &sent);
        if (handles_of(message)) kal_close(handle);
    }
    // `file`: where the file that came with it is put; without, it is closed.
    std::optional<Message> receive(std::uintptr_t* file = nullptr) {
        std::array<std::byte, openhal::wire::kMaxMessage> bytes;
        std::array<kal_handle, 4>          handles;
        kal_message    in{sizeof(kal_message), bytes.data(), bytes.size(), handles.data(), handles.size()};
        kal_completion done{.size = sizeof(kal_completion)};
        if (kal_event_recv(queue, mine, &in, 1) != kal_ok) return std::nullopt;
        if (kal_event_wait(queue, &done, 1, 20'000'000'000) != 1) {
            kal_event_cancel(queue, 1);
            kal_event_wait(queue, &done, 1, 20'000'000'000);
            return std::nullopt;
        }
        if (done.result < 0) return std::nullopt;
        if (done.count && file) *file = handles[0].h;
        else if (done.count) kal_close(handles[0]);
        auto message = decode(std::span(bytes).first(static_cast<std::size_t>(done.result)));
        return message ? std::optional(*std::move(message)) : std::nullopt;
    }
};
static_assert(openhal::conformance::GpuHarness<User>);

// An object's handle is its number here.
struct Numbers {
    template <class T> std::uint64_t number_of(T h) { return reinterpret_cast<std::uint64_t>(h); }
};
template <class T> T numbered(std::uint64_t n) { return reinterpret_cast<T>(n); }

// A program that writes its commands to the connection, a few at a time, and reads what they answer.
struct Caller : User {
    std::span<std::byte> replies;
    std::uint32_t        next { 1 };
    std::uint64_t        unit { 0 };    // which the provider says memory is given in

    Caller() {
        const auto hello = receive();
        if (const auto* refused = hello ? std::get_if<provider::Refused>(&*hello) : nullptr) skip(refused->reasons.front());
        expect(fatal(hello && std::holds_alternative<provider::Hello>(*hello)));
        unit             = std::get<provider::Hello>(*hello).memory_unit;
        const auto takes = receive();
        expect(fatal(takes && std::holds_alternative<Takes>(*takes)));
        replies = give(65536).second;
    }
    std::pair<std::uint32_t, std::span<std::byte>> give(std::uint64_t bytes) {
        const auto at = memory(bytes);
        send(provider::Memory{next, bytes});
        return {next++, at};
    }
    // Told of nothing more once the conversation has ended.
    template <class C> C& ask(C& c) {
        std::vector<std::byte> bytes;
        Numbers                ids;
        venus::Writer          out(bytes, ids);
        const venus::VkCommandStreamDescriptionMESA all{.resourceId = 1, .offset = 0, .size = replies.size()};
        out.command(command::vkSetReplyCommandStreamMESA{.pStream = &all});
        out.command(c, venus::kWantsReply);
        std::ranges::fill(replies.first(8), std::byte{0xff});
        send(Commands{bytes});
        // The connection's commands are carried out before its next message is read: a ring that is not there is asked for by a
        // memory, whose arrival nothing says, so the reply itself is waited for.
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (std::atomic_ref(*reinterpret_cast<std::uint32_t*>(replies.data())).load() == ~0u && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::microseconds(50));
        std::this_thread::sleep_for(std::chrono::microseconds(500));
        const std::vector<std::byte> answered(replies.begin(), replies.end());
        venus::Reply_reader(answered).reply(c);
        return c;
    }
    template <class C> void say(const C& c) {
        std::vector<std::byte> bytes;
        Numbers                ids;
        venus::Writer(bytes, ids).command(c);
        send(Commands{bytes});
    }
};

// A program with a device made of the first card there is.
struct Card : Caller {
    static constexpr std::uint32_t   kTimeline = 5;
    VkInstance                       instance = numbered<VkInstance>(10);
    VkPhysicalDevice                 card     = numbered<VkPhysicalDevice>(11);
    VkDevice                         device   = numbered<VkDevice>(12);
    VkQueue                          queue    = numbered<VkQueue>(13);
    VkPhysicalDeviceMemoryProperties types {};

    // `bound`: its queue to a timeline. `first`: the card's memory is asked about before there is a device.
    explicit Card(bool bound = false, bool first = true) {
        const VkInstanceCreateInfo of{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        command::vkCreateInstance  create{.pCreateInfo = &of, .pInstance = &instance};
        ask(create);
        if (create.ret == VK_ERROR_INCOMPATIBLE_DRIVER) skip("no graphics card here has a driver for Vulkan");
        expect(fatal(eq(int{create.ret}, int{VK_SUCCESS})));
        std::uint32_t                       count = 1;
        command::vkEnumeratePhysicalDevices list{.instance = instance, .pPhysicalDeviceCount = &count, .pPhysicalDevices = &card};
        ask(list);
        if (count == 0) skip("no card here takes a program's memory");
        command::vkGetPhysicalDeviceMemoryProperties about{.physicalDevice = card, .pMemoryProperties = &types};
        if (first) ask(about);

        const float                   priority = 1;
        const VkDeviceQueueCreateInfo wanted{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1, .pQueuePriorities = &priority};
        const VkDeviceCreateInfo      with{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &wanted};
        command::vkCreateDevice       make{.physicalDevice = card, .pCreateInfo = &with, .pDevice = &device};
        expect(fatal(eq(int{ask(make).ret}, int{VK_SUCCESS})));
        if (!first) ask(about);
        expect(fatal(types.memoryTypeCount > 0 && types.memoryTypeCount <= VK_MAX_MEMORY_TYPES));
        const venus::VkDeviceQueueTimelineInfoMESA timeline{.sType = venus::Listed<venus::VkDeviceQueueTimelineInfoMESA>::type, .ringIdx = kTimeline};
        const VkDeviceQueueInfo2                   which{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_INFO_2, .pNext = &timeline};
        if (bound) say(command::vkGetDeviceQueue2{.device = device, .pQueueInfo = &which, .pQueue = &queue});
        else say(command::vkGetDeviceQueue{.device = device, .pQueue = &queue});
    }

    // A buffer whose memory is of this type, under the numbers from `at` on: made as `with` says of its size.
    VkBuffer buffer(std::uint64_t at, std::uint32_t type, const std::function<std::shared_ptr<void>(VkMemoryAllocateInfo&)>& with) {
        const VkBufferCreateInfo size{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 5000, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
        VkBuffer                 made_buffer = numbered<VkBuffer>(at);
        command::vkCreateBuffer  made{.device = device, .pCreateInfo = &size, .pBuffer = &made_buffer};
        expect(fatal(eq(int{ask(made).ret}, int{VK_SUCCESS})));
        VkMemoryRequirements                   needs{};
        command::vkGetBufferMemoryRequirements asks{.device = device, .buffer = made_buffer, .pMemoryRequirements = &needs};
        ask(asks);
        expect(fatal((needs.memoryTypeBits >> type & 1) != 0u));
        VkMemoryAllocateInfo      what{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = needs.size, .memoryTypeIndex = type};
        const auto                kept = with(what);
        VkDeviceMemory            held = numbered<VkDeviceMemory>(at + 1);
        command::vkAllocateMemory take{.device = device, .pAllocateInfo = &what, .pMemory = &held};
        expect(fatal(eq(int{ask(take).ret}, int{VK_SUCCESS})));
        command::vkBindBufferMemory bind{.device = device, .buffer = made_buffer, .memory = held};
        expect(eq(int{ask(bind).ret}, int{VK_SUCCESS}));
        return made_buffer;
    }
    // The card fills 4096 bytes of a buffer, from its fourth on; what is given is not waited for.
    void fill(std::uint64_t at, VkBuffer buffer, std::uint32_t value) {
        const VkCommandPoolCreateInfo pool_info{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        VkCommandPool                 pool = numbered<VkCommandPool>(at + 2);
        say(command::vkCreateCommandPool{.device = device, .pCreateInfo = &pool_info, .pCommandPool = &pool});
        const VkCommandBufferAllocateInfo one{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .commandBufferCount = 1};
        VkCommandBuffer                   commands = numbered<VkCommandBuffer>(at + 3);
        say(command::vkAllocateCommandBuffers{.device = device, .pAllocateInfo = &one, .pCommandBuffers = &commands});
        const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        say(command::vkBeginCommandBuffer{.commandBuffer = commands, .pBeginInfo = &begin});
        say(command::vkCmdFillBuffer{.commandBuffer = commands, .dstBuffer = buffer, .dstOffset = 4, .size = 4096, .data = value});
        say(command::vkEndCommandBuffer{.commandBuffer = commands});
        const VkSubmitInfo submit{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &commands};
        say(command::vkQueueSubmit{.queue = queue, .submitCount = 1, .pSubmits = &submit});
    }
    void idle() {
        command::vkQueueWaitIdle all{.queue = queue};
        expect(eq(int{ask(all).ret}, int{VK_SUCCESS}));
    }
    static bool filled(std::span<const std::byte> memory, std::uint32_t value) {
        const auto word = [&](std::size_t i) { std::uint32_t v; std::memcpy(&v, memory.data() + 4 * i, 4); return v; };
        return word(0) == 0 && word(1) == value && word(1024) == value && word(1025) == 0;
    }
    void release(std::uint64_t at) {
        say(command::vkDestroyCommandPool{.device = device, .commandPool = numbered<VkCommandPool>(at + 2)});
        say(command::vkDestroyBuffer{.device = device, .buffer = numbered<VkBuffer>(at)});
        say(command::vkFreeMemory{.device = device, .memory = numbered<VkDeviceMemory>(at + 1)});
    }
    // The types a program maps.
    std::vector<std::uint32_t> seen() const {
        std::vector<std::uint32_t> out;
        for (std::uint32_t t = 0; t < types.memoryTypeCount; ++t)
            if (types.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) out.push_back(t);
        return out;
    }
};

}  // namespace

UTest Provider__KeepsTheConversation{"Provider.KeepsTheConversation", tag{"gpu"}, clause{"HAL-GPU-CONVERSATION"}, [] {
    User user;
    const auto first = user.receive();
    expect(fatal(first.has_value()));
    if (const auto* refused = std::get_if<provider::Refused>(&*first)) skip(refused->reasons.front());

    User again;
    const auto report = openhal::conformance::check_gpu(again);
    expect(report.ok()) << (report.failed.empty() ? "" : report.failed.front());
}};

UTest Provider__ACardWritesToAProgramsMemory{"Provider.ACardWritesToAProgramsMemory", tag{"gpu"}, clause{"HAL-GPU-MEMORY"}, [] {
    Card           user;
    constexpr auto kSeen = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    const auto     all   = std::span(user.types.memoryTypes).first(user.types.memoryTypeCount);
    expect(std::ranges::any_of(all, [](const auto& t) { return (t.propertyFlags & kSeen) == kSeen; }));
    expect(std::ranges::any_of(all, [](const auto& t) { return t.propertyFlags == VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT; }));

    // For every type a program maps: a buffer in memory of the program's own, which the card fills.
    for (const auto type : user.seen()) {
        const std::uint64_t  at = 100 * (type + 1);
        std::span<std::byte> memory;
        std::uint32_t        id = 0;
        const auto buffer = user.buffer(at, type, [&](VkMemoryAllocateInfo& what) {
            std::tie(id, memory) = user.give((what.allocationSize + user.unit - 1) / user.unit * user.unit);
            const auto from = std::make_shared<venus::VkImportMemoryResourceInfoMESA>(venus::Listed<venus::VkImportMemoryResourceInfoMESA>::type, nullptr, id);
            what.pNext = from.get();
            return from;
        });
        user.send(provider::Forget{id});    // the driver holds it still
        user.fill(at, buffer, 0x11223344u + type);
        user.idle();
        expect(Card::filled(memory, 0x11223344u + type)) << type;
        user.release(at);
    }
    // A number of memory nothing was given for.
    const venus::VkImportMemoryResourceInfoMESA none{.sType = venus::Listed<venus::VkImportMemoryResourceInfoMESA>::type, .resourceId = 999};
    const VkMemoryAllocateInfo what{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &none, .allocationSize = 4096, .memoryTypeIndex = 0};
    VkDeviceMemory             held = numbered<VkDeviceMemory>(9000);
    command::vkAllocateMemory  take{.device = user.device, .pAllocateInfo = &what, .pMemory = &held};
    expect(eq(int{user.ask(take).ret}, int{VK_ERROR_INVALID_EXTERNAL_HANDLE}));
    user.say(command::vkDestroyDevice{.device = user.device});
    command::vkEnumerateInstanceVersion still{};
    std::uint32_t                       version = 0;
    still.pApiVersion = &version;
    user.ask(still);
    expect(version >= VK_API_VERSION_1_1);
}};

UTest Provider__SaysOfACardWhatAProgramCanUse{"Provider.SaysOfACardWhatAProgramCanUse", tag{"gpu"}, clause{"HAL-GPU-MEMORY"}, [] {
    Card user;
    // Its group names it by the number the program gave it.
    std::uint32_t                   count = 1;
    VkPhysicalDeviceGroupProperties group{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GROUP_PROPERTIES};
    command::vkEnumeratePhysicalDeviceGroups groups{.instance = user.instance, .pPhysicalDeviceGroupCount = &count, .pPhysicalDeviceGroupProperties = &group};
    user.ask(groups);
    std::uint64_t named_by = 0;
    std::memcpy(&named_by, user.replies.data() + 52, sizeof named_by);    // after the counts and the group's head
    expect(eq(count, 1u) and eq(group.physicalDeviceCount, 1u) and eq(named_by, std::uint64_t{11}));
    // The extensions are those whose commands are known here, and those that say what commands of the format do.
    count = 0;
    command::vkEnumerateDeviceExtensionProperties list{.physicalDevice = user.card, .pPropertyCount = &count};
    user.ask(list);
    std::vector<VkExtensionProperties> all(count);
    list.pProperties = all.data();
    user.ask(list);
    expect(eq(all.size(), std::size_t{count}) and count > 1);
    const auto named = [&](std::string_view name) { return std::ranges::any_of(all, [&](const auto& e) { return name == e.extensionName; }); };
    constexpr std::array<std::string_view, 3> kOfTheFormat{"VK_KHR_external_memory_fd", "VK_KHR_external_semaphore_fd", "VK_KHR_external_fence_fd"};
    expect(std::ranges::all_of(kOfTheFormat, named) and !named("VK_EXT_external_memory_host") and !named("VK_KHR_ray_tracing_pipeline"));
    const auto known = [&](const VkExtensionProperties& e) {
        return std::ranges::contains(kOfTheFormat, std::string_view(e.extensionName))
               || std::ranges::any_of(venus::kExtensions, [&](const auto& k) { return std::string_view(k.name) == e.extensionName && k.version >= e.specVersion; });
    };
    expect(std::ranges::all_of(all, known));
}};

// What is shown of a card's memory is learned from a device: one made to be asked, or the program's.
UTest Provider__ACardsMemoryIsTheSameBeforeADeviceAndAfter{"Provider.ACardsMemoryIsTheSameBeforeADeviceAndAfter", tag{"gpu"}, clause{"HAL-GPU-MEMORY"}, [] {
    const Card before, after{false, false};
    expect(fatal(eq(before.types.memoryTypeCount, after.types.memoryTypeCount)));
    expect(eq(before.types.memoryHeapCount, after.types.memoryHeapCount));
    expect(!after.seen().empty());
    for (std::uint32_t i = 0; i < before.types.memoryTypeCount; ++i)
        expect(eq(before.types.memoryTypes[i].propertyFlags, after.types.memoryTypes[i].propertyFlags) and eq(before.types.memoryTypes[i].heapIndex, after.types.memoryTypes[i].heapIndex));
}};

UTest Provider__MemoryNobodyGaveIsLent{"Provider.MemoryNobodyGaveIsLent", tag{"gpu"}, clause{"HAL-GPU-MEMORY"}, [] {
    Card user;
    for (const auto type : user.seen()) {
        const std::uint64_t at     = 100 * (type + 1);
        const auto          buffer = user.buffer(at, type, [](VkMemoryAllocateInfo&) { return std::shared_ptr<void>(); });
        user.send(Lend{at + 1, 70});
        std::uintptr_t file   = 0;
        const auto     answer = user.receive(&file);
        const auto*    lent   = answer ? std::get_if<Lent>(&*answer) : nullptr;
        expect(fatal(lent && lent->memory == 70 && lent->bytes >= 5000 && lent->bytes % user.unit == 0));
        void* region = nullptr;
        expect(fatal(eq(kal_map_file(kal_file{file}, 0, lent->bytes, (kal::map::write | kal::map::shared).bits, &region), int{kal_ok})));
        kal::fs::close(kal_file{file});
        user.fill(at, buffer, 0x55667788u + type);
        user.idle();
        expect(Card::filled({static_cast<const std::byte*>(region), 5000}, 0x55667788u + type)) << type;
        user.send(provider::Forget{70});
        user.release(at);
        kal_map_release(region, lent->bytes);
    }
    // What is no memory, and what the host does not see.
    user.send(Lend{12, 71});
    const auto answer = user.receive();
    expect(answer && std::holds_alternative<Kept>(*answer));
}};

UTest Provider__AQueuesFenceIsSignalledWhenItHasDoneItsWork{"Provider.AQueuesFenceIsSignalledWhenItHasDoneItsWork", tag{"gpu"}, clause{"HAL-GPU-CONVERSATION"}, [] {
    Card       user(true);
    const auto types = user.seen();
    expect(fatal(!types.empty()));
    std::span<std::byte> memory;
    const auto buffer = user.buffer(100, types.front(), [&](VkMemoryAllocateInfo& what) {
        std::uint32_t id     = 0;
        std::tie(id, memory) = user.give((what.allocationSize + user.unit - 1) / user.unit * user.unit);
        const auto from = std::make_shared<venus::VkImportMemoryResourceInfoMESA>(venus::Listed<venus::VkImportMemoryResourceInfoMESA>::type, nullptr, id);
        what.pNext = from.get();
        return from;
    });
    // Nothing but the fence says that the card is ready; and what was asked comes before the device goes.
    for (std::uint32_t round = 1; round <= 20; ++round) {
        user.fill(100 * round, buffer, round);
        user.send(Fence{Card::kTimeline, round});
        const auto  answer = user.receive();
        const auto* is     = answer ? std::get_if<Signalled>(&*answer) : nullptr;
        expect(fatal(is && is->timeline == Card::kTimeline && is->number == round));
        expect(Card::filled(memory, round)) << round;
    }
    user.send(Fence{Card::kTimeline, 99});
    user.say(command::vkDestroyDevice{.device = user.device});
    const auto  answer = user.receive();
    const auto* is     = answer ? std::get_if<Signalled>(&*answer) : nullptr;
    expect(is && is->number == 99);
    user.send(Fence{Card::kTimeline, 100});
    const auto  last  = user.receive();
    const auto* ended = last ? std::get_if<provider::Ended>(&*last) : nullptr;
    expect(ended && ended->reason.contains("timeline"));
}};

// What a program in a machine does when a fence's or a semaphore's state goes to somebody else there, or comes from there: many
// times over, since one that is not taken back, or is there twice, is found by the next that uses it.
UTest Provider__AFenceAndASemaphoreChangeHands{"Provider.AFenceAndASemaphoreChangeHands", tag{"gpu"}, clause{"HAL-GPU-CONVERSATION"}, [] {
    Card                          user(true);
    const VkExportFenceCreateInfo gives{.sType = VK_STRUCTURE_TYPE_EXPORT_FENCE_CREATE_INFO, .handleTypes = VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT};
    const VkFenceCreateInfo       fence_info{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .pNext = &gives};
    VkFence                       fence = numbered<VkFence>(50), end = numbered<VkFence>(51);
    command::vkCreateFence        one{.device = user.device, .pCreateInfo = &fence_info, .pFence = &fence}, two{.device = user.device, .pCreateInfo = &fence_info, .pFence = &end};
    expect(fatal(eq(int{user.ask(one).ret}, int{VK_SUCCESS}) and eq(int{user.ask(two).ret}, int{VK_SUCCESS})));
    const VkExportSemaphoreCreateInfo also{.sType = VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO, .handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT};
    const VkSemaphoreCreateInfo       semaphore_info{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &also};
    VkSemaphore                       semaphore = numbered<VkSemaphore>(52);
    command::vkCreateSemaphore        three{.device = user.device, .pCreateInfo = &semaphore_info, .pSemaphore = &semaphore};
    expect(fatal(eq(int{user.ask(three).ret}, int{VK_SUCCESS})));

    const auto submit = [&](const VkSemaphore* wait, const VkSemaphore* signal, VkFence with) {
        constexpr VkPipelineStageFlags kAll = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        const VkSubmitInfo what{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = wait ? 1u : 0u, .pWaitSemaphores = wait, .pWaitDstStageMask = wait ? &kAll : nullptr,
                                .signalSemaphoreCount = signal ? 1u : 0u, .pSignalSemaphores = signal};
        user.say(command::vkQueueSubmit{.queue = user.queue, .submitCount = 1, .pSubmits = &what, .fence = with});
    };
    const auto status = [&](VkFence of) {
        command::vkGetFenceStatus asked{.device = user.device, .fence = of};
        return int{user.ask(asked).ret};
    };
    const venus::VkImportSemaphoreResourceInfoMESA comes{.sType = venus::Listed<venus::VkImportSemaphoreResourceInfoMESA>::type, .semaphore = semaphore};
    for (int round = 0; round < 50; ++round) {
        submit(nullptr, &semaphore, fence);    // signalled, and both states go away
        user.say(command::vkResetFenceResourceMESA{.device = user.device, .fence = fence});
        expect(fatal(eq(status(fence), int{VK_NOT_READY}))) << round;
        user.say(command::vkWaitSemaphoreResourceMESA{.device = user.device, .semaphore = semaphore});
        // One comes from elsewhere, and work of the program's waits for it.
        user.say(command::vkImportSemaphoreResourceMESA{.device = user.device, .pImportSemaphoreResourceInfo = &comes});
        submit(&semaphore, nullptr, end);
        command::vkWaitForFences wait{.device = user.device, .fenceCount = 1, .pFences = &end, .waitAll = VK_TRUE, .timeout = 10'000'000'000};
        expect(fatal(eq(int{user.ask(wait).ret}, int{VK_SUCCESS}))) << round;
        command::vkResetFences reset{.device = user.device, .fenceCount = 1, .pFences = &end};
        user.ask(reset);
    }
    const VkPhysicalDeviceExternalSemaphoreInfo which{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO, .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT};
    VkExternalSemaphoreProperties               about{.sType = VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
    command::vkGetPhysicalDeviceExternalSemaphoreProperties asked{.physicalDevice = user.card, .pExternalSemaphoreInfo = &which, .pExternalSemaphoreProperties = &about};
    user.ask(asked);
    expect(eq(about.externalSemaphoreFeatures, 0u)) << "no file goes out";
}};

UTest Provider__AProgramThatGoesIsNoticedWhileTheConnectionWaits{"Provider.AProgramThatGoesIsNoticedWhileTheConnectionWaits", tag{"gpu"}, clause{"HAL-GPU-CONVERSATION"}, [] {
    const auto began = std::chrono::steady_clock::now();
    {
        Caller user;
        const venus::VkRingMonitorInfoMESA watched{.sType = venus::Listed<venus::VkRingMonitorInfoMESA>::type, .maxReportingPeriodMicroseconds = 20'000};
        const venus::VkRingCreateInfoMESA  ring{.sType = venus::Listed<venus::VkRingCreateInfoMESA>::type, .pNext = &watched, .resourceId = 1, .size = 65536,
                                                .headOffset = 32768, .tailOffset = 32772, .statusOffset = 32776, .bufferOffset = 36864, .bufferSize = 4096};
        user.say(command::vkCreateRingMESA{.ring = 5, .pCreateInfo = &ring});
        user.say(command::vkWaitRingSeqnoMESA{.ring = 5, .seqno = 8});
        // Its writer takes the word that says it is there away, and it comes back.
        std::atomic_ref status(*reinterpret_cast<std::uint32_t*>(user.replies.data() + 32776));
        for (int round = 0; round < 3; ++round) {
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (!(status.load() & 4) && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            expect((status.fetch_and(~4u) & 4) != 0u) << round;
        }
        for (int i = 0; i < 40; ++i) user.send(Commands{});    // which are read, and kept
    }    // the provider's thread is waited for
    expect(std::chrono::steady_clock::now() - began < std::chrono::seconds(15));
}};

// Two rings that wait for each other hold nobody but themselves: the connection is read, and all of it ends with the program.
UTest Provider__RingsThatWaitForEachOtherEndWithTheirProgram{"Provider.RingsThatWaitForEachOtherEndWithTheirProgram", tag{"gpu"}, clause{"HAL-GPU-UNTRUSTED"}, [] {
    const auto began = std::chrono::steady_clock::now();
    {
        Caller user;
        for (const std::uint32_t i : {0u, 1u}) {
            const std::uint32_t               at = 16384 * (i + 1);
            const venus::VkRingCreateInfoMESA ring{.sType = venus::Listed<venus::VkRingCreateInfoMESA>::type, .resourceId = 1, .offset = at, .size = 16384,
                                                   .headOffset = 0, .tailOffset = 4, .statusOffset = 8, .bufferOffset = 4096, .bufferSize = 4096};
            user.say(command::vkCreateRingMESA{.ring = 5 + i, .pCreateInfo = &ring});
        }
        std::uint32_t                       version = 0;
        command::vkEnumerateInstanceVersion asks{.pApiVersion = &version};
        expect(eq(int{user.ask(asks).ret}, int{VK_SUCCESS})) << "both rings are there";
        for (const std::uint32_t i : {0u, 1u}) {
            std::vector<std::byte> bytes;
            Numbers                ids;
            venus::Writer(bytes, ids).command(command::vkWaitRingSeqnoMESA{.ring = 6 - i, .seqno = 4000});
            const auto at = user.replies.data() + 16384 * (i + 1);
            std::memcpy(at + 4096, bytes.data(), bytes.size());
            std::atomic_ref(*reinterpret_cast<std::uint32_t*>(at + 4)).store(static_cast<std::uint32_t>(bytes.size()));
            user.say(command::vkNotifyRingMESA{.ring = 5 + i});
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        version = 0;
        expect(eq(int{user.ask(asks).ret}, int{VK_SUCCESS}) && version != 0u) << "the connection is read meanwhile";
    }    // the provider's thread is waited for, and its rings' end with it
    expect(std::chrono::steady_clock::now() - began < std::chrono::seconds(10));
}};

UTest Provider__MoreRingsThanAProgramHasThreadsAreRefused{"Provider.MoreRingsThanAProgramHasThreadsAreRefused", tag{"gpu"}, clause{"HAL-GPU-UNTRUSTED"}, [] {
    Caller                            user;
    const venus::VkRingCreateInfoMESA ring{.sType = venus::Listed<venus::VkRingCreateInfoMESA>::type, .resourceId = 1, .size = 65536,
                                           .headOffset = 0, .tailOffset = 4, .statusOffset = 8, .bufferOffset = 4096, .bufferSize = 4096};
    for (std::uint32_t i = 0; i < 1025; ++i) user.say(command::vkCreateRingMESA{.ring = 5 + i, .pCreateInfo = &ring});
    const auto  answer = user.receive();
    const auto* ended  = answer ? std::get_if<provider::Ended>(&*answer) : nullptr;
    expect(fatal(ended != nullptr));
    expect(ended->reason.contains("rings")) << ended->reason;
}};

UTest Provider__ANumberNamesAnObjectOfItsKindOnly{"Provider.ANumberNamesAnObjectOfItsKindOnly", tag{"gpu"}, clause{"HAL-GPU-UNTRUSTED"}, [] {
    Caller                     user;
    VkInstance                 instance = numbered<VkInstance>(10);
    const VkInstanceCreateInfo of{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    command::vkCreateInstance  create{.pCreateInfo = &of, .pInstance = &instance};
    user.ask(create);
    if (create.ret == VK_ERROR_INCOMPATIBLE_DRIVER) skip("no graphics card here has a driver for Vulkan");
    expect(fatal(eq(int{create.ret}, int{VK_SUCCESS})));
    // The instance where a device is meant.
    user.say(command::vkDeviceWaitIdle{.device = numbered<VkDevice>(10)});
    const auto answer = user.receive();
    const auto* ended = answer ? std::get_if<provider::Ended>(&*answer) : nullptr;
    expect(fatal(ended != nullptr));
    expect(ended->reason.contains("vkDeviceWaitIdle"));
    expect(!user.receive().has_value());
}};

UTest Provider__WhatIsNoCommandIsNotCarriedOut{"Provider.WhatIsNoCommandIsNotCarriedOut", tag{"gpu"}, clause{"HAL-GPU-UNTRUSTED"}, [] {
    std::mt19937_64 random{20261225};
    int             ended = 0;
    for (int round = 0; round < 60; ++round) {
        Caller                 user;
        std::vector<std::byte> bytes;
        Numbers                ids;
        venus::Writer          out(bytes, ids);
        const venus::VkRingCreateInfoMESA ring{.sType = venus::Listed<venus::VkRingCreateInfoMESA>::type, .resourceId = 1, .size = 65536,
                                               .headOffset = 0, .tailOffset = 4, .statusOffset = 8, .bufferOffset = 4096, .bufferSize = 4096};
        const venus::VkCommandStreamDescriptionMESA replies{.resourceId = 1, .size = 4096};
        out.command(command::vkCreateRingMESA{.ring = 5, .pCreateInfo = &ring});
        out.command(command::vkSetReplyCommandStreamMESA{.pStream = &replies});
        out.command(command::vkExecuteCommandStreamsMESA{.streamCount = 1, .pStreams = &replies});
        for (auto n = 1 + random() % 4; n > 0; --n) bytes[random() % bytes.size()] = static_cast<std::byte>(random());
        user.send(Commands{bytes});
        user.send(Tell{77, 0});    // no ring has this number: the conversation ends here at the latest
        const auto answer = user.receive();
        ended += answer && std::holds_alternative<provider::Ended>(*answer);
    }
    expect(eq(ended, 60));
}};

UTest Provider__WhatFailsAndNobodyAskedForEndsTheConversation{"Provider.WhatFailsAndNobodyAskedForEndsTheConversation", tag{"gpu"}, clause{"HAL-GPU-CONVERSATION"}, [] {
    Caller                     user;
    VkInstance                 instance = numbered<VkInstance>(10);
    const char*                unknown  = "VK_KHR_no_such_extension";
    const VkInstanceCreateInfo of{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .enabledExtensionCount = 1, .ppEnabledExtensionNames = &unknown};
    command::vkCreateInstance  create{.pCreateInfo = &of, .pInstance = &instance};
    expect(int{user.ask(create).ret} < 0);    // who asks is told
    user.say(create);
    const auto  answer = user.receive();
    const auto* ended  = answer ? std::get_if<provider::Ended>(&*answer) : nullptr;
    expect(fatal(ended != nullptr));
    expect(ended->reason.contains("vkCreateInstance answers"));
}};
