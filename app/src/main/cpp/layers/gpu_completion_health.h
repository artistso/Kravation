#pragma once
#include <atomic>
#include <vulkan/vulkan.h>

// Sticky, thread-safe first-failure latch. VK_SUCCESS is the only result that
// certifies a completed GPU operation; timeout and every error fail closed.
// This does not wait, retry, recover the device, or retain Vulkan resources.
class GpuCompletionHealth {
public:
    bool observe(VkResult result) noexcept {
        if (result != VK_SUCCESS) {
            int expected = VK_SUCCESS;
            first_.compare_exchange_strong(expected, static_cast<int>(result), std::memory_order_acq_rel);
        }
        return healthy();
    }
    bool healthy() const noexcept { return first_.load(std::memory_order_acquire) == VK_SUCCESS; }
    VkResult firstFailure() const noexcept { return static_cast<VkResult>(first_.load(std::memory_order_acquire)); }
private:
    std::atomic<int> first_{VK_SUCCESS};
};

// Invoke consume only when a valid mapping exists and the fence reported
// success. Failure reporting is delegated to the owner (which must latch it
// before waking renderer/save waiters). The owner must separately serialize
// buffer reuse and prevent new work after a fault.
template<class Consume, class Fail>
bool consumeCompletedReadback(GpuCompletionHealth& health, VkResult waitResult, bool mapped,
                              Consume consume, Fail fail) {
    if (waitResult != VK_SUCCESS) { fail(waitResult); return false; }
    if (!mapped) { fail(VK_ERROR_MEMORY_MAP_FAILED); return false; }
    if (!health.healthy()) return false;
    consume();
    return true;
}
