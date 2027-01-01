// A card, as both directions use it.
module;
#include <vulkan/vulkan_core.h>
module openhal.codec.card;

import std;

namespace openhal::codec::card {

void check(VkResult result, std::string_view what) {
    if (result < 0) throw Failed{std::format("{} (Vulkan says {})", what, static_cast<int>(result))};
}

std::expected<std::vector<std::shared_ptr<Card>>, std::string> Card::all(PFN_vkGetInstanceProcAddr loader) try {
    Functions of;
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(loader(nullptr, "vkCreateInstance"));
    if (!create) return std::unexpected("there is no Vulkan here");
    const VkApplicationInfo about{.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "openhal-codec", .apiVersion = VK_API_VERSION_1_3};
    const VkInstanceCreateInfo made{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &about};
    VkInstance instance;
    if (const auto r = create(&made, nullptr, &instance); r != VK_SUCCESS) return std::unexpected(std::format("no graphics card has a driver here (Vulkan says {})", static_cast<int>(r)));
    of.of_instance([&](const char* name) { return loader(instance, name); });
    const std::shared_ptr<void> held{instance, [ends = of.vkDestroyInstance](void* it) { ends(static_cast<VkInstance>(it), nullptr); }};
    if (!of.vkGetPhysicalDeviceVideoCapabilitiesKHR) return std::unexpected("the Vulkan here knows nothing of video");
    std::uint32_t count = 0;
    of.vkEnumeratePhysicalDevices(instance, &count, nullptr);
    std::vector<VkPhysicalDevice> there(count);
    of.vkEnumeratePhysicalDevices(instance, &count, there.data());

    std::vector<std::shared_ptr<Card>> out;
    std::string why = "no graphics card here codes video";
    for (const auto physical : there) {
        std::shared_ptr<Card> card{new Card};
        card->instance_ = held, card->vk = of, card->physical = physical;
        VkPhysicalDeviceExternalMemoryHostPropertiesEXT host{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};
        VkPhysicalDeviceProperties2 properties{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &host};
        of.vkGetPhysicalDeviceProperties2(physical, &properties);
        card->is = properties.properties;
        if (card->is.apiVersion < VK_API_VERSION_1_3) continue;
        of.vkGetPhysicalDeviceMemoryProperties(physical, &card->memory_);

        std::uint32_t n = 0;
        of.vkEnumerateDeviceExtensionProperties(physical, nullptr, &n, nullptr);
        std::vector<VkExtensionProperties> known(n);
        of.vkEnumerateDeviceExtensionProperties(physical, nullptr, &n, known.data());
        std::vector<const char*> taken;
        const auto takes = [&](const char* name) { return std::ranges::any_of(known, [&](const auto& e) { return std::string_view{e.extensionName} == name; }) && (taken.push_back(name), true); };
        if (!takes(VK_KHR_VIDEO_QUEUE_EXTENSION_NAME) || !takes(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME)) continue;
        const bool out_ = takes(VK_KHR_VIDEO_ENCODE_QUEUE_EXTENSION_NAME) && takes(VK_KHR_VIDEO_ENCODE_H265_EXTENSION_NAME);
        const bool in   = takes(VK_KHR_VIDEO_DECODE_QUEUE_EXTENSION_NAME) && takes(VK_KHR_VIDEO_DECODE_H265_EXTENSION_NAME);
        card->maps = takes(VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);
        card->page = std::max<VkDeviceSize>(host.minImportedHostPointerAlignment, 1);

        of.vkGetPhysicalDeviceQueueFamilyProperties2(physical, &n, nullptr);
        std::vector<VkQueueFamilyVideoPropertiesKHR> video(n, {.sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_VIDEO_PROPERTIES_KHR});
        std::vector<VkQueueFamilyProperties2> families(n, {.sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2});
        for (std::uint32_t i = 0; i < n; ++i) families[i].pNext = &video[i];
        of.vkGetPhysicalDeviceQueueFamilyProperties2(physical, &n, families.data());
        std::optional<std::uint32_t> computes, encodes, decodes;
        for (std::uint32_t i = 0; i < n; ++i) {
            const auto flags = families[i].queueFamilyProperties.queueFlags;
            // One that does nothing but compute is not held up by what is drawn.
            if ((flags & VK_QUEUE_COMPUTE_BIT) != 0 && (!computes || (flags & VK_QUEUE_GRAPHICS_BIT) == 0)) computes = i;
            if (out_ && (flags & VK_QUEUE_VIDEO_ENCODE_BIT_KHR) != 0 && (video[i].videoCodecOperations & VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR) != 0) encodes = i;
            if (in && (flags & VK_QUEUE_VIDEO_DECODE_BIT_KHR) != 0 && (video[i].videoCodecOperations & VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR) != 0) decodes = i;
        }
        if (!computes || (!encodes && !decodes)) continue;
        if (encodes) card->does |= VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR;
        if (decodes) card->does |= VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR;

        const std::array<float, 8> first{1, 1, 1, 1, 1, 1, 1, 1};
        std::vector<VkDeviceQueueCreateInfo> queues;
        for (const auto& family : {computes, encodes, decodes})
            if (family && !std::ranges::contains(queues, *family, &VkDeviceQueueCreateInfo::queueFamilyIndex))
                queues.push_back({.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = *family,
                                  .queueCount = family == computes ? 1u : std::min(families[*family].queueFamilyProperties.queueCount, 8u), .pQueuePriorities = first.data()});
        VkPhysicalDeviceVulkan12Features twelve{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .timelineSemaphore = VK_TRUE};
        VkPhysicalDeviceVulkan13Features thirteen{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, .pNext = &twelve, .synchronization2 = VK_TRUE};
        const VkDeviceCreateInfo wanted{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &thirteen, .queueCreateInfoCount = static_cast<std::uint32_t>(queues.size()), .pQueueCreateInfos = queues.data(),
                                        .enabledExtensionCount = static_cast<std::uint32_t>(taken.size()), .ppEnabledExtensionNames = taken.data()};
        if (const auto r = of.vkCreateDevice(physical, &wanted, nullptr, &card->device); r != VK_SUCCESS) {
            why = std::format("{} cannot be used (Vulkan says {})", card->is.deviceName, static_cast<int>(r));
            continue;
        }
        card->vk.of_device([&](const char* name) { return of.vkGetDeviceProcAddr(card->device, name); });
        const auto give = [&](std::uint32_t family, std::uint32_t index) {
            auto q = std::make_unique<Queue>();
            q->family = family;
            card->vk.vkGetDeviceQueue(card->device, family, index, &q->queue);
            return q;
        };
        card->computes = give(*computes, 0);
        const auto every = [&](std::optional<std::uint32_t> family, auto& into) {
            if (family) for (std::uint32_t i = 0; i < std::ranges::find(queues, *family, &VkDeviceQueueCreateInfo::queueFamilyIndex)->queueCount; ++i) into.push_back(give(*family, i));
        };
        every(encodes, card->encodes);
        every(decodes, card->decodes);
        out.push_back(std::move(card));
    }
    if (out.empty()) return std::unexpected(why);
    return out;
} catch (const Failed& failed) {
    return std::unexpected(failed.what());
}

Card::~Card() { if (device) vk.vkDestroyDevice(device, nullptr); }

std::uint32_t Card::type(std::uint32_t allowed, VkMemoryPropertyFlags wanted, VkMemoryPropertyFlags better) const {
    for (const auto flags : {wanted | better, wanted})
        for (std::uint32_t i = 0; i < memory_.memoryTypeCount; ++i)
            if ((allowed >> i & 1) != 0 && (memory_.memoryTypes[i].propertyFlags & flags) == flags) return i;
    throw Failed{"the card has no memory of this kind"};
}

void Card::submit(Queue& to, VkCommandBuffer commands, std::initializer_list<Point> waits, Point makes) const {
    const auto semaphore = [](const Point& p) { return VkSemaphoreSubmitInfo{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = p.line, .value = p.value, .stageMask = p.stage}; };
    const auto first = waits | std::views::filter([](const Point& p) { return p.value != 0; }) | std::views::transform(semaphore) | std::ranges::to<std::vector>();
    const auto then  = semaphore(makes);
    const VkCommandBufferSubmitInfo these{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = commands};
    const VkSubmitInfo2 all{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .waitSemaphoreInfoCount = static_cast<std::uint32_t>(first.size()), .pWaitSemaphoreInfos = first.data(), .commandBufferInfoCount = 1,
                            .pCommandBufferInfos = &these, .signalSemaphoreInfoCount = 1, .pSignalSemaphoreInfos = &then};
    const std::scoped_lock held{to.lock};
    check(vk.vkQueueSubmit2(to.queue, 1, &all, VK_NULL_HANDLE), "the card takes no more work");
}

#define OPENHAL_MADE(type, ends) [](const Card& c, type it) { c.vk.ends(c.device, it, nullptr); }

namespace {
Made<VkDeviceMemory> allocate(const Cards& card, VkDeviceSize bytes, std::uint32_t type, const void* next = nullptr) {
    const VkMemoryAllocateInfo how{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = next, .allocationSize = bytes, .memoryTypeIndex = type};
    VkDeviceMemory it;
    check(card->vk.vkAllocateMemory(card->device, &how, nullptr, &it), "the card has no memory left");
    return {card, it, OPENHAL_MADE(VkDeviceMemory, vkFreeMemory)};
}
Made<VkBuffer> make_buffer(const Cards& card, VkDeviceSize bytes, VkBufferUsageFlags usage, const void* next) {
    const VkBufferCreateInfo how{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = next, .size = bytes, .usage = usage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    VkBuffer it;
    check(card->vk.vkCreateBuffer(card->device, &how, nullptr, &it), "the card makes no such buffer");
    return {card, it, OPENHAL_MADE(VkBuffer, vkDestroyBuffer)};
}
}  // namespace

Buffer buffer(const Cards& card, VkDeviceSize bytes, VkBufferUsageFlags usage, Lies lies, const VkVideoProfileListInfoKHR* profiles) {
    Buffer out;
    out.buffer = make_buffer(card, bytes, usage, profiles);
    VkMemoryRequirements needs;
    card->vk.vkGetBufferMemoryRequirements(card->device, out.buffer.get(), &needs);
    constexpr auto kHere = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    out.memory = allocate(card, needs.size, lies == Lies::card ? card->type(needs.memoryTypeBits, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
                                                              : card->type(needs.memoryTypeBits, kHere, lies == Lies::read_here ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT : 0));
    check(card->vk.vkBindBufferMemory(card->device, out.buffer.get(), out.memory.get(), 0), "the card does not take its own memory");
    if (lies != Lies::card) {
        void* at;
        check(card->vk.vkMapMemory(card->device, out.memory.get(), 0, VK_WHOLE_SIZE, 0, &at), "the card's memory cannot be mapped");
        out.bytes = {static_cast<std::byte*>(at), static_cast<std::size_t>(bytes)};
    }
    return out;
}

Image image(const Cards& card, VkFormat format, VkExtent2D size, std::uint32_t layers, VkImageUsageFlags usage, const VkVideoProfileListInfoKHR* profiles, std::span<const std::uint32_t> families) {
    Image out;
    const VkImageCreateInfo how{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = profiles, .imageType = VK_IMAGE_TYPE_2D, .format = format, .extent = {size.width, size.height, 1}, .mipLevels = 1,
                                .arrayLayers = layers, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage,
                                .sharingMode = families.size() > 1 ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE, .queueFamilyIndexCount = static_cast<std::uint32_t>(families.size()),
                                .pQueueFamilyIndices = families.data(), .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    VkImage it;
    check(card->vk.vkCreateImage(card->device, &how, nullptr, &it), "the card makes no such picture");
    out.image = {card, it, OPENHAL_MADE(VkImage, vkDestroyImage)};
    VkMemoryRequirements needs;
    card->vk.vkGetImageMemoryRequirements(card->device, it, &needs);
    out.memory = allocate(card, needs.size, card->type(needs.memoryTypeBits, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT));
    check(card->vk.vkBindImageMemory(card->device, it, out.memory.get(), 0), "the card does not take its own memory");
    for (std::uint32_t layer = 0; layer < layers; ++layer) {
        const VkImageViewUsageCreateInfo only{.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO, .usage = usage & ~VkImageUsageFlags{VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT}};
        const VkImageViewCreateInfo view{.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .pNext = &only, .image = it, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format, .components = {},
                                         .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, layer, 1}};
        VkImageView made;
        check(card->vk.vkCreateImageView(card->device, &view, nullptr, &made), "the card shows no such picture");
        out.views.emplace_back(card, made, OPENHAL_MADE(VkImageView, vkDestroyImageView));
    }
    return out;
}

std::optional<Mapped::At> Mapped::at(std::span<std::byte> bytes, const std::shared_ptr<const void>& holds) {
    constexpr std::size_t kMost = 16;
    if (!card_->maps) return std::nullopt;
    const auto  first = reinterpret_cast<std::uintptr_t>(bytes.data()), from = first / card_->page * card_->page;
    const auto  size  = (first + bytes.size() + card_->page - 1) / card_->page * card_->page - from;
    auto* const start = reinterpret_cast<std::byte*>(from);
    const auto  word  = static_cast<std::uint32_t>((first - from) / 4);
    for (auto& one : all_)
        if (one.from == start && one.bytes == size) return one.used = ++uses_, At{one.buffer.buffer.get(), word};
    try {
        constexpr auto kHost = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
        VkMemoryHostPointerPropertiesEXT types{.sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
        check(card_->vk.vkGetMemoryHostPointerPropertiesEXT(card_->device, kHost, start, &types), "");
        const VkExternalMemoryBufferCreateInfo outside{.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = kHost};
        One one{.from = start, .bytes = size, .holds = holds, .used = ++uses_};
        one.buffer.buffer = make_buffer(card_, size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &outside);
        VkMemoryRequirements needs;
        card_->vk.vkGetBufferMemoryRequirements(card_->device, one.buffer.buffer.get(), &needs);
        const VkImportMemoryHostPointerInfoEXT given{.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT, .handleType = kHost, .pHostPointer = start};
        one.buffer.memory = allocate(card_, size, card_->type(needs.memoryTypeBits & types.memoryTypeBits, 0), &given);
        check(card_->vk.vkBindBufferMemory(card_->device, one.buffer.buffer.get(), one.buffer.memory.get(), 0), "");
        // No more than a coder's places are ever under way, so the one used longest ago is not.
        if (all_.size() == kMost) all_.erase(std::ranges::min_element(all_, {}, &One::used));
        return At{all_.emplace_back(std::move(one)).buffer.buffer.get(), word};
    } catch (const Failed&) {
        return std::nullopt;
    }
}

std::array<VkBufferImageCopy, 2> Laid::copies(std::uint32_t layer) const {
    return {{{.bufferOffset = 0, .bufferRowLength = light_stride(), .bufferImageHeight = height, .imageSubresource = {VK_IMAGE_ASPECT_PLANE_0_BIT, 0, layer, 1}, .imageExtent = {width, height, 1}},
             {.bufferOffset = VkDeviceSize{4} * colours_at(), .bufferRowLength = halved ? light_stride() / 2 : light_stride(), .bufferImageHeight = halved ? height / 2 : height,
              .imageSubresource = {VK_IMAGE_ASPECT_PLANE_1_BIT, 0, layer, 1}, .imageExtent = {halved ? width / 2 : width, halved ? height / 2 : height, 1}}}};
}

Change::Change(Cards card, std::span<const std::uint32_t> words, bool halved, bool deep) : card_{std::move(card)} {
    const auto& vk = card_->vk;
    const std::array<VkDescriptorSetLayoutBinding, 2> binds{{{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}, {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}}};
    const VkDescriptorSetLayoutCreateInfo set{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 2, .pBindings = binds.data()};
    VkDescriptorSetLayout b;
    check(vk.vkCreateDescriptorSetLayout(card_->device, &set, nullptr, &b), "the card takes no program");
    binds_ = {card_, b, OPENHAL_MADE(VkDescriptorSetLayout, vkDestroyDescriptorSetLayout)};
    const VkPushConstantRange numbers{VK_SHADER_STAGE_COMPUTE_BIT, 0, 64};
    const VkPipelineLayoutCreateInfo layout{.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &b, .pushConstantRangeCount = 1, .pPushConstantRanges = &numbers};
    VkPipelineLayout l;
    check(vk.vkCreatePipelineLayout(card_->device, &layout, nullptr, &l), "the card takes no program");
    layout_ = {card_, l, OPENHAL_MADE(VkPipelineLayout, vkDestroyPipelineLayout)};
    const VkShaderModuleCreateInfo code{.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = words.size_bytes(), .pCode = words.data()};
    VkShaderModule m;
    check(vk.vkCreateShaderModule(card_->device, &code, nullptr, &m), "the card takes no program");
    const Made<VkShaderModule> module{card_, m, OPENHAL_MADE(VkShaderModule, vkDestroyShaderModule)};
    const std::array<VkBool32, 2> are{halved, deep};
    const std::array<VkSpecializationMapEntry, 2> entries{{{0, 0, 4}, {1, 4, 4}}};
    const VkSpecializationInfo special{2, entries.data(), sizeof are, are.data()};
    const VkComputePipelineCreateInfo how{.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                          .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main", .pSpecializationInfo = &special}, .layout = l};
    VkPipeline p;
    check(vk.vkCreateComputePipelines(card_->device, VK_NULL_HANDLE, 1, &how, nullptr, &p), "the card takes no program");
    pipeline_ = {card_, p, OPENHAL_MADE(VkPipeline, vkDestroyPipeline)};
}

void Change::record(VkCommandBuffer into, VkBuffer from, VkBuffer to, std::span<const std::uint32_t> numbers, std::uint32_t groups_x, std::uint32_t groups_y) const {
    const auto& vk = card_->vk;
    const std::array<VkDescriptorBufferInfo, 2> buffers{{{from, 0, VK_WHOLE_SIZE}, {to, 0, VK_WHOLE_SIZE}}};
    std::array<VkWriteDescriptorSet, 2> writes;
    for (std::uint32_t i = 0; i < 2; ++i) writes[i] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = i, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &buffers[i]};
    vk.vkCmdBindPipeline(into, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_.get());
    vk.vkCmdPushDescriptorSetKHR(into, VK_PIPELINE_BIND_POINT_COMPUTE, layout_.get(), 0, 2, writes.data());
    vk.vkCmdPushConstants(into, layout_.get(), VK_SHADER_STAGE_COMPUTE_BIT, 0, static_cast<std::uint32_t>(numbers.size_bytes()), numbers.data());
    vk.vkCmdDispatch(into, groups_x, groups_y, 1);
}

Commands::Commands(Cards card, std::uint32_t family) : card_{std::move(card)} {
    const VkCommandPoolCreateInfo how{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, .queueFamilyIndex = family};
    VkCommandPool pool;
    check(card_->vk.vkCreateCommandPool(card_->device, &how, nullptr, &pool), "the card takes no commands");
    pool_ = {card_, pool, OPENHAL_MADE(VkCommandPool, vkDestroyCommandPool)};
    const VkCommandBufferAllocateInfo one{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    check(card_->vk.vkAllocateCommandBuffers(card_->device, &one, &commands_), "the card takes no commands");
}
VkCommandBuffer Commands::begin() {
    check(card_->vk.vkResetCommandPool(card_->device, pool_.get(), 0), "the card takes no commands");
    const VkCommandBufferBeginInfo once{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    check(card_->vk.vkBeginCommandBuffer(commands_, &once), "the card takes no commands");
    return commands_;
}
VkCommandBuffer Commands::end() {
    check(card_->vk.vkEndCommandBuffer(commands_), "the card refuses its commands");
    return commands_;
}

Made<VkSemaphore> line(const Cards& card) {
    const VkSemaphoreTypeCreateInfo counts{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE};
    const VkSemaphoreCreateInfo how{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &counts};
    VkSemaphore it;
    check(card->vk.vkCreateSemaphore(card->device, &how, nullptr, &it), "the card counts nothing");
    return {card, it, OPENHAL_MADE(VkSemaphore, vkDestroySemaphore)};
}
bool comes(const Card& card, VkSemaphore line, std::uint64_t value) {
    const VkSemaphoreWaitInfo how{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, .semaphoreCount = 1, .pSemaphores = &line, .pValues = &value};
    return card.vk.vkWaitSemaphores(card.device, &how, 5'000'000'000) == VK_SUCCESS;
}

Made<VkVideoSessionKHR> session(const Cards& card, const VkVideoSessionCreateInfoKHR& of, std::vector<Made<VkDeviceMemory>>& memory) {
    VkVideoSessionKHR it;
    check(card->vk.vkCreateVideoSessionKHR(card->device, &of, nullptr, &it), "the card codes no such sequence");
    Made<VkVideoSessionKHR> out{card, it, OPENHAL_MADE(VkVideoSessionKHR, vkDestroyVideoSessionKHR)};
    std::uint32_t n = 0;
    card->vk.vkGetVideoSessionMemoryRequirementsKHR(card->device, it, &n, nullptr);
    std::vector<VkVideoSessionMemoryRequirementsKHR> needs(n, {.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_MEMORY_REQUIREMENTS_KHR});
    card->vk.vkGetVideoSessionMemoryRequirementsKHR(card->device, it, &n, needs.data());
    std::vector<VkBindVideoSessionMemoryInfoKHR> binds;
    for (const auto& r : needs) {
        memory.push_back(allocate(card, r.memoryRequirements.size, card->type(r.memoryRequirements.memoryTypeBits, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)));
        binds.push_back({.sType = VK_STRUCTURE_TYPE_BIND_VIDEO_SESSION_MEMORY_INFO_KHR, .memoryBindIndex = r.memoryBindIndex, .memory = memory.back().get(), .memoryOffset = 0, .memorySize = r.memoryRequirements.size});
    }
    check(card->vk.vkBindVideoSessionMemoryKHR(card->device, it, n, binds.data()), "the card does not take its own memory");
    return out;
}

void turn(const Card& card, VkCommandBuffer into, VkImage image, std::uint32_t first, std::uint32_t layers, const Turns& how) {
    const VkImageMemoryBarrier2 one{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, .srcStageMask = how.after, .srcAccessMask = how.wrote, .dstStageMask = how.before, .dstAccessMask = how.reads,
                                    .oldLayout = how.from, .newLayout = how.to, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = image,
                                    .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, first, layers}};
    const VkDependencyInfo all{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &one};
    card.vk.vkCmdPipelineBarrier2(into, &all);
}
void written(const Card& card, VkCommandBuffer into, VkPipelineStageFlags2 after, VkAccessFlags2 wrote, VkPipelineStageFlags2 before, VkAccessFlags2 reads) {
    const VkMemoryBarrier2 one{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = after, .srcAccessMask = wrote, .dstStageMask = before, .dstAccessMask = reads};
    const VkDependencyInfo all{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &one};
    card.vk.vkCmdPipelineBarrier2(into, &all);
}

}  // namespace openhal::codec::card
