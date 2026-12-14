#pragma once

#include <vulkan/vulkan.h>
#include <mutex>
#include <cstdint>

// Host-side external synchronization for the one graphics/compute queue.
// Does not wait for GPU work, protect command pools/semaphores/resources,
// establish GPU dependencies, or protect device lifetime. The owner must stop
// and join every queue user before tearing down the device or this object.
class VulkanQueueSync {
public:
    VulkanQueueSync() = default;
    VulkanQueueSync(const VulkanQueueSync&) = delete;
    VulkanQueueSync& operator=(const VulkanQueueSync&) = delete;

    VkResult submit(VkQueue queue, std::uint32_t count, const VkSubmitInfo* submits, VkFence fence) {
        std::lock_guard<std::mutex> lock(mutex_);
        return vkQueueSubmit(queue, count, submits, fence);
    }
    // vkDeviceWaitIdle requires external synchronization of all queues on the
    // device. This is valid only while the application owns a single queue and
    // every submitter uses this same mutex. It can block; do not hold other
    // locks needed by submitters or call on the input thread.
    VkResult waitDeviceIdle(VkDevice device) {
        std::lock_guard<std::mutex> lock(mutex_);
        return vkDeviceWaitIdle(device);
    }
    // For components whose existing APIs lock a caller-supplied queue mutex.
    // Do not call submit()/waitDeviceIdle() while already holding this mutex.
    std::mutex& mutex() noexcept { return mutex_; }
private:
    std::mutex mutex_;
};
