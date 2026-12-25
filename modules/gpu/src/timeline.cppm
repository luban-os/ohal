// openhal.gpu.timeline: a queue whose user asks when it has done what it was given (openhal §11.6). The format binds a queue to
// a timeline's number when it is made (`VkDeviceQueueTimelineInfoMESA`).
module;
#include <vulkan/vulkan_core.h>
export module openhal.gpu.timeline;

import std;
import openhal.gpu.objects;

export namespace openhal::gpu {

class Timeline : public std::enable_shared_from_this<Timeline> {
public:
    Timeline(std::shared_ptr<const Side> device, VkDevice handle, VkQueue queue)
        : giving(device->queues->giving(queue)), side_(std::move(device)), device_(handle), queue_(queue) {}

    VkDevice device() const { return device_; }
    // Held by whoever gives the queue something: its commands come from a ring, and what this asks of it from the connection.
    const std::shared_ptr<std::mutex> giving;
    // `done` is called on a thread of the timeline's when the queue has done what it was given until now, one after another.
    void fence(std::function<void()> done);
    // Before the device goes, and once: what was asked has been told when this returns.
    void finish();
    // Its thread ends when it can. It may be waiting in the driver, so nothing waits for it.
    void leave();

private:
    struct Asked {
        VkFence               fence {};    // none where the driver takes no more: nothing is waited for
        std::function<void()> done;
    };
    void wait();
    std::thread last();

    std::shared_ptr<const Side> side_;
    VkDevice                    device_;
    VkQueue                     queue_;
    std::mutex                  mutex_;
    std::condition_variable     given_;
    std::deque<Asked>           asked_;
    bool                        last_ { false };
    std::thread                 thread_;
};

}  // namespace openhal::gpu

module :private;

namespace openhal::gpu {

void Timeline::fence(std::function<void()> done) {
    const VkFenceCreateInfo info{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence                 fence{};
    const auto&             vk = side_->vk;
    if (vk.vkCreateFence(device_, &info, nullptr, &fence) == VK_SUCCESS) {
        const std::lock_guard one(*giving);
        if (vk.vkQueueSubmit(queue_, 0, nullptr, fence) != VK_SUCCESS) {
            vk.vkDestroyFence(device_, fence, nullptr);
            fence = {};
        }
    }
    const std::lock_guard lock(mutex_);
    if (last_) return;    // nobody is there to be told
    asked_.push_back({fence, std::move(done)});
    given_.notify_one();
    if (!thread_.joinable()) thread_ = std::thread([self = shared_from_this()] { self->wait(); });
}

void Timeline::wait() {
    std::unique_lock lock(mutex_);
    for (;;) {
        given_.wait(lock, [this] { return last_ || !asked_.empty(); });
        if (asked_.empty()) return;
        const auto next = std::move(asked_.front());
        asked_.pop_front();
        lock.unlock();
        if (next.fence) {
            side_->vk.vkWaitForFences(device_, 1, &next.fence, VK_TRUE, std::numeric_limits<std::uint64_t>::max());
            side_->vk.vkDestroyFence(device_, next.fence, nullptr);
        }
        next.done();
        lock.lock();
    }
}

std::thread Timeline::last() {
    const std::lock_guard lock(mutex_);
    last_ = true;
    given_.notify_one();
    return std::move(thread_);
}

void Timeline::finish() {
    if (auto thread = last(); thread.joinable()) thread.join();
}

void Timeline::leave() {
    if (auto thread = last(); thread.joinable()) thread.detach();
}

}  // namespace openhal::gpu
