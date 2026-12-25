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
import openkal.conn;
import openkal.event;
import openkal.fs;
import openkal.map;
import openkal.types;

using namespace mcpplibs::mtest;
using namespace openhal::gpu;
namespace venus = luban::venus;
namespace command = luban::venus::command;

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
            provider::serve(theirs.h);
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
    std::optional<Message> receive() {
        std::array<std::byte, kMaxMessage> bytes;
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
        if (const auto* refused = hello ? std::get_if<Refused>(&*hello) : nullptr) skip(refused->reasons.front());
        expect(fatal(hello && std::holds_alternative<Hello>(*hello)));
        unit    = std::get<Hello>(*hello).memory_unit;
        replies = give(65536).second;
    }
    std::pair<std::uint32_t, std::span<std::byte>> give(std::uint64_t bytes) {
        const auto at = memory(bytes);
        send(Memory{next, bytes});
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

}  // namespace

UTest Provider__KeepsTheConversation{"Provider.KeepsTheConversation", tag{"gpu"}, clause{"HAL-GPU-CONVERSATION"}, [] {
    User user;
    const auto first = user.receive();
    expect(fatal(first.has_value()));
    if (const auto* refused = std::get_if<Refused>(&*first)) skip(refused->reasons.front());

    User again;
    const auto report = openhal::conformance::check_gpu(again);
    expect(report.ok()) << (report.failed.empty() ? "" : report.failed.front());
}};

UTest Provider__ACardWritesToAProgramsMemory{"Provider.ACardWritesToAProgramsMemory", tag{"gpu"}, clause{"HAL-GPU-MEMORY"}, [] {
    Caller user;
    VkInstance             instance = numbered<VkInstance>(10);
    const VkInstanceCreateInfo of{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    command::vkCreateInstance  create{.pCreateInfo = &of, .pInstance = &instance};
    user.ask(create);
    if (create.ret == VK_ERROR_INCOMPATIBLE_DRIVER) skip("no graphics card here has a driver for Vulkan");
    expect(fatal(eq(int{create.ret}, int{VK_SUCCESS})));

    std::uint32_t                       count = 1;
    VkPhysicalDevice                    card  = numbered<VkPhysicalDevice>(11);
    command::vkEnumeratePhysicalDevices list{.instance = instance, .pPhysicalDeviceCount = &count, .pPhysicalDevices = &card};
    user.ask(list);
    if (count == 0) skip("no card here takes a program's memory");

    VkPhysicalDeviceMemoryProperties             types{};
    command::vkGetPhysicalDeviceMemoryProperties about{.physicalDevice = card, .pMemoryProperties = &types};
    user.ask(about);
    expect(fatal(types.memoryTypeCount > 0 && types.memoryTypeCount <= VK_MAX_MEMORY_TYPES));
    constexpr auto kSeen = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    const auto     all   = std::span(types.memoryTypes).first(types.memoryTypeCount);
    expect(std::ranges::any_of(all, [](const auto& t) { return (t.propertyFlags & kSeen) == kSeen; }));
    expect(std::ranges::any_of(all, [](const auto& t) { return t.propertyFlags == VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT; }));

    const float                   priority = 1;
    const VkDeviceQueueCreateInfo wanted{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1, .pQueuePriorities = &priority};
    const VkDeviceCreateInfo      with{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &wanted};
    VkDevice                      device = numbered<VkDevice>(12);
    command::vkCreateDevice       make{.physicalDevice = card, .pCreateInfo = &with, .pDevice = &device};
    expect(fatal(eq(int{user.ask(make).ret}, int{VK_SUCCESS})));
    VkQueue queue = numbered<VkQueue>(13);
    user.say(command::vkGetDeviceQueue{.device = device, .pQueue = &queue});

    // For every type a program maps: a buffer in memory of the program's own, which the card fills.
    for (std::uint32_t type = 0; type < types.memoryTypeCount; ++type) {
        if (!(types.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) continue;
        const std::uint64_t      at = 100 * (type + 1);
        const VkBufferCreateInfo size{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 5000, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
        VkBuffer                 buffer = numbered<VkBuffer>(at);
        command::vkCreateBuffer  made{.device = device, .pCreateInfo = &size, .pBuffer = &buffer};
        expect(fatal(eq(int{user.ask(made).ret}, int{VK_SUCCESS})));
        VkMemoryRequirements                   needs{};
        command::vkGetBufferMemoryRequirements asks{.device = device, .buffer = buffer, .pMemoryRequirements = &needs};
        user.ask(asks);
        expect(fatal((needs.memoryTypeBits >> type & 1) != 0u));

        const auto [id, memory] = user.give((needs.size + user.unit - 1) / user.unit * user.unit);
        const venus::VkImportMemoryResourceInfoMESA from{.sType = venus::Listed<venus::VkImportMemoryResourceInfoMESA>::type, .resourceId = id};
        const VkMemoryAllocateInfo what{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &from, .allocationSize = needs.size, .memoryTypeIndex = type};
        VkDeviceMemory             held = numbered<VkDeviceMemory>(at + 1);
        command::vkAllocateMemory  take{.device = device, .pAllocateInfo = &what, .pMemory = &held};
        expect(fatal(eq(int{user.ask(take).ret}, int{VK_SUCCESS})));
        user.send(Forget{id});    // the driver holds it still
        command::vkBindBufferMemory bind{.device = device, .buffer = buffer, .memory = held};
        expect(eq(int{user.ask(bind).ret}, int{VK_SUCCESS}));

        const VkCommandPoolCreateInfo pool_info{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        VkCommandPool                 pool = numbered<VkCommandPool>(at + 2);
        user.say(command::vkCreateCommandPool{.device = device, .pCreateInfo = &pool_info, .pCommandPool = &pool});
        const VkCommandBufferAllocateInfo one{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .commandBufferCount = 1};
        VkCommandBuffer                   commands = numbered<VkCommandBuffer>(at + 3);
        user.say(command::vkAllocateCommandBuffers{.device = device, .pAllocateInfo = &one, .pCommandBuffers = &commands});
        const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        user.say(command::vkBeginCommandBuffer{.commandBuffer = commands, .pBeginInfo = &begin});
        user.say(command::vkCmdFillBuffer{.commandBuffer = commands, .dstBuffer = buffer, .dstOffset = 4, .size = 4096, .data = 0x11223344u + type});
        user.say(command::vkEndCommandBuffer{.commandBuffer = commands});
        const VkSubmitInfo submit{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &commands};
        user.say(command::vkQueueSubmit{.queue = queue, .submitCount = 1, .pSubmits = &submit});
        command::vkQueueWaitIdle idle{.queue = queue};
        expect(eq(int{user.ask(idle).ret}, int{VK_SUCCESS}));

        const auto word = [&](std::size_t i) { std::uint32_t v; std::memcpy(&v, memory.data() + 4 * i, 4); return v; };
        expect(eq(word(0), 0u) and eq(word(1), 0x11223344u + type) and eq(word(1024), 0x11223344u + type) and eq(word(1025), 0u));
        user.say(command::vkDestroyCommandPool{.device = device, .commandPool = pool});
        user.say(command::vkDestroyBuffer{.device = device, .buffer = buffer});
        user.say(command::vkFreeMemory{.device = device, .memory = held});
    }
    // A number of memory nothing was given for.
    const venus::VkImportMemoryResourceInfoMESA none{.sType = venus::Listed<venus::VkImportMemoryResourceInfoMESA>::type, .resourceId = 999};
    const VkMemoryAllocateInfo what{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &none, .allocationSize = 4096, .memoryTypeIndex = 0};
    VkDeviceMemory             held = numbered<VkDeviceMemory>(9000);
    command::vkAllocateMemory  take{.device = device, .pAllocateInfo = &what, .pMemory = &held};
    expect(eq(int{user.ask(take).ret}, int{VK_ERROR_INVALID_EXTERNAL_HANDLE}));
    user.say(command::vkDestroyDevice{.device = device});
    command::vkEnumerateInstanceVersion still{};
    std::uint32_t                       version = 0;
    still.pApiVersion = &version;
    user.ask(still);
    expect(version >= VK_API_VERSION_1_1);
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
    const auto* ended = answer ? std::get_if<Ended>(&*answer) : nullptr;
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
        ended += answer && std::holds_alternative<Ended>(*answer);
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
    const auto* ended  = answer ? std::get_if<Ended>(&*answer) : nullptr;
    expect(fatal(ended != nullptr));
    expect(ended->reason.contains("vkCreateInstance answers"));
}};
