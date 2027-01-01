// openhal.codec.card: a graphics card that codes video by Vulkan, as both directions use it: its queues, memory of its own, of the
// user's and for a picture, and the programs that change pixels into planes and back. What fails throws `Failed`.
module;
#include <vulkan/vulkan_core.h>
export module openhal.codec.card;

import std;
export import openhal.codec;

export namespace openhal::codec::card {

struct Failed : std::runtime_error { using std::runtime_error::runtime_error; };
void check(VkResult result, std::string_view what);

#define OPENHAL_OF_INSTANCE(X) \
    X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties2) X(vkGetPhysicalDeviceQueueFamilyProperties2) X(vkGetPhysicalDeviceMemoryProperties) \
    X(vkEnumerateDeviceExtensionProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr) X(vkGetPhysicalDeviceVideoCapabilitiesKHR) X(vkGetPhysicalDeviceVideoFormatPropertiesKHR)
#define OPENHAL_OF_DEVICE(X) \
    X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) \
    X(vkAllocateMemory) X(vkFreeMemory) X(vkBindBufferMemory) X(vkBindImageMemory) X(vkMapMemory) X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateCommandPool) X(vkDestroyCommandPool) \
    X(vkAllocateCommandBuffers) X(vkResetCommandPool) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkQueueSubmit2) X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkWaitSemaphores) \
    X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) X(vkCreateComputePipelines) \
    X(vkDestroyPipeline) X(vkCmdBindPipeline) X(vkCmdPushConstants) X(vkCmdDispatch) X(vkCmdPipelineBarrier2) X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) X(vkCmdPushDescriptorSetKHR) \
    X(vkGetMemoryHostPointerPropertiesEXT) X(vkCreateQueryPool) X(vkDestroyQueryPool) X(vkGetQueryPoolResults) X(vkCmdResetQueryPool) X(vkCmdBeginQuery) X(vkCmdEndQuery) \
    X(vkCreateVideoSessionKHR) X(vkDestroyVideoSessionKHR) X(vkGetVideoSessionMemoryRequirementsKHR) X(vkBindVideoSessionMemoryKHR) X(vkCreateVideoSessionParametersKHR) \
    X(vkDestroyVideoSessionParametersKHR) X(vkCmdBeginVideoCodingKHR) X(vkCmdEndVideoCodingKHR) X(vkCmdControlVideoCodingKHR)
// Of one direction alone: none where the card has not got it.
#define OPENHAL_OF_A_WAY(X) X(vkCmdEncodeVideoKHR) X(vkGetEncodedVideoSessionParametersKHR) X(vkCmdDecodeVideoKHR)

// By its name, each from who has it.
struct Functions {
#define X(name) PFN_##name name { nullptr };
    OPENHAL_OF_INSTANCE(X) OPENHAL_OF_DEVICE(X) OPENHAL_OF_A_WAY(X)
#undef X
#define X(name) name = reinterpret_cast<PFN_##name>(get(#name));
    void of_instance(const auto& get) { OPENHAL_OF_INSTANCE(X) }
    void of_device(const auto& get) { OPENHAL_OF_DEVICE(X) OPENHAL_OF_A_WAY(X) }
#undef X
};

// Where commands go. Whoever gives some holds its lock.
struct Queue {
    std::uint32_t family { 0 };
    VkQueue       queue {};
    std::mutex    lock;
};

class Card {
public:
    // Those of this system that code video, or why there is none.
    static std::expected<std::vector<std::shared_ptr<Card>>, std::string> all(PFN_vkGetInstanceProcAddr loader);
    ~Card();

    Functions                                 vk;
    VkPhysicalDevice                          physical {};
    VkDevice                                  device {};
    VkPhysicalDeviceProperties                is {};
    VkVideoCodecOperationFlagsKHR             does {};        // in both directions
    std::unique_ptr<Queue>                    computes;
    std::vector<std::unique_ptr<Queue>>       encodes, decodes;
    bool                                      maps { false };    // takes a program's memory as its own
    VkDeviceSize                              page { 4096 };     // in pieces of so many bytes

    // The one of `of` fewest coders use.
    Queue& next(const std::vector<std::unique_ptr<Queue>>& of) { return *of[turn_++ % of.size()]; }
    std::uint32_t type(std::uint32_t allowed, VkMemoryPropertyFlags wanted, VkMemoryPropertyFlags better = 0) const;
    // Until a line has come to a value; 0 is always so.
    struct Point { VkSemaphore line; std::uint64_t value; VkPipelineStageFlags2 stage { VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT }; };
    void submit(Queue& to, VkCommandBuffer commands, std::initializer_list<Point> waits, Point makes) const;

private:
    Card() = default;
    std::shared_ptr<void>            instance_;
    VkPhysicalDeviceMemoryProperties memory_ {};
    std::atomic<std::size_t>         turn_ { 0 };
};
using Cards = std::shared_ptr<Card>;

// What a card made, and lets go of with this.
template <class T>
class Made {
public:
    Made() = default;
    Made(Cards card, T it, void (*ends)(const Card&, T)) : card_{std::move(card)}, it_{it}, ends_{ends} {}
    Made(Made&& o) noexcept : card_{std::move(o.card_)}, it_{std::exchange(o.it_, T{})}, ends_{o.ends_} {}
    Made& operator=(Made&& o) noexcept { return std::swap(card_, o.card_), std::swap(it_, o.it_), std::swap(ends_, o.ends_), *this; }
    ~Made() { if (it_) ends_(*card_, it_); }
    T get() const { return it_; }
    const T* at() const { return &it_; }
    explicit operator bool() const { return it_ != T{}; }

private:
    Cards  card_;
    T      it_ {};
    void (*ends_)(const Card&, T) { nullptr };
};

struct Buffer {
    Made<VkDeviceMemory> memory;
    Made<VkBuffer>       buffer;
    std::span<std::byte> bytes;                  // where it is mapped here
};
enum class Lies { card, here, read_here };       // in its own memory; where this program writes; where it reads
Buffer buffer(const Cards& card, VkDeviceSize bytes, VkBufferUsageFlags usage, Lies lies, const VkVideoProfileListInfoKHR* profiles = nullptr);

struct Image {
    Made<VkDeviceMemory>           memory;
    Made<VkImage>                  image;
    std::vector<Made<VkImageView>> views;        // one a layer
};
Image image(const Cards& card, VkFormat format, VkExtent2D size, std::uint32_t layers, VkImageUsageFlags usage, const VkVideoProfileListInfoKHR* profiles, std::span<const std::uint32_t> families);

// A program's memory as the card's. The same is known again for as long as this is there, and is held for so long.
class Mapped {
public:
    explicit Mapped(Cards card) : card_{std::move(card)} {}
    struct At { VkBuffer buffer; std::uint32_t word; };    // and where in it, in words of 32 bits
    // None where the card does not take it: the caller copies.
    std::optional<At> at(std::span<std::byte> bytes, const std::shared_ptr<const void>& holds);

private:
    struct One { Buffer buffer; std::byte* from; std::size_t bytes; std::shared_ptr<const void> holds; std::uint64_t used; };
    Cards            card_;
    std::vector<One> all_;
    std::uint64_t    uses_ { 0 };
};

// How planes lie in a buffer, strides in samples and in words.
struct Laid {
    std::uint32_t width { 0 }, height { 0 };     // what is coded, which may be more than what is seen
    bool          halved { true }, deep { false };
    std::uint32_t light_stride() const { return (width + 63) / 64 * 64; }
    std::uint32_t words(std::uint32_t samples) const { return samples / (deep ? 2 : 4); }
    std::uint32_t colours_at() const { return words(light_stride()) * height; }
    std::uint32_t colours_stride() const { return halved ? words(light_stride()) : words(light_stride()) * 2; }
    VkDeviceSize  bytes() const { return VkDeviceSize{4} * (colours_at() + colours_stride() * (halved ? height / 2 : height)); }
    std::array<VkBufferImageCopy, 2> copies(std::uint32_t layer) const;
};

// One of the two programs of shaders/.
class Change {
public:
    Change(Cards card, std::span<const std::uint32_t> words, bool halved, bool deep);
    void record(VkCommandBuffer into, VkBuffer from, VkBuffer to, std::span<const std::uint32_t> numbers, std::uint32_t groups_x, std::uint32_t groups_y) const;

private:
    Cards                       card_;
    Made<VkDescriptorSetLayout> binds_;
    Made<VkPipelineLayout>      layout_;
    Made<VkPipeline>            pipeline_;
};

// Commands for one queue, recorded anew for each picture.
class Commands {
public:
    Commands() = default;
    Commands(Cards card, std::uint32_t family);
    VkCommandBuffer begin();
    VkCommandBuffer end();

private:
    Cards               card_;
    Made<VkCommandPool> pool_;
    VkCommandBuffer     commands_ {};
};

Made<VkSemaphore> line(const Cards& card);       // that counts up
// Waits until it has come to `value`; false where that takes longer than a picture can.
bool comes(const Card& card, VkSemaphore line, std::uint64_t value);

Made<VkVideoSessionKHR> session(const Cards& card, const VkVideoSessionCreateInfoKHR& of, std::vector<Made<VkDeviceMemory>>& memory);

struct Turns { VkImageLayout from, to; VkPipelineStageFlags2 after; VkAccessFlags2 wrote; VkPipelineStageFlags2 before; VkAccessFlags2 reads; };
void turn(const Card& card, VkCommandBuffer into, VkImage image, std::uint32_t first, std::uint32_t layers, const Turns& how);
void written(const Card& card, VkCommandBuffer into, VkPipelineStageFlags2 after, VkAccessFlags2 wrote, VkPipelineStageFlags2 before, VkAccessFlags2 reads);

}  // namespace openhal::codec::card
