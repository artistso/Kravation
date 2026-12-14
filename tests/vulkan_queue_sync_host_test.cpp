#include "core/vulkan_queue_sync.h"
#include <atomic>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <thread>
#include <vector>

static std::atomic<int> active{0}, submissions{0}, idles{0}, start{0};
static std::atomic<bool> failSubmit{false}, failIdle{false};
static void enter() {
    assert(active.fetch_add(1) == 0); // all queue-host operations share the lock
    for (int i = 0; i < 20; ++i) std::this_thread::yield();
}
static void leave() { assert(active.fetch_sub(1) == 1); }
extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkQueueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo*, VkFence) {
    assert(queue != VK_NULL_HANDLE && count == 1); enter(); ++submissions; leave();
    return failSubmit.load() ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
}
extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkDeviceWaitIdle(VkDevice device) {
    assert(device != VK_NULL_HANDLE); enter(); ++idles; leave();
    return failIdle.load() ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
}
int main() {
    VulkanQueueSync sync;
    auto queue = reinterpret_cast<VkQueue>(static_cast<std::uintptr_t>(1));
    auto device = reinterpret_cast<VkDevice>(static_cast<std::uintptr_t>(2));
    VkSubmitInfo info{}; info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    constexpr int threads = 8, iterations = 200;
    std::vector<std::thread> workers;
    for (int t = 0; t < threads; ++t) workers.emplace_back([&, t] {
        ++start;
        while (start.load() != threads) std::this_thread::yield();
        for (int i = 0; i < iterations; ++i) {
            if (t == 0) {
                assert(sync.waitDeviceIdle(device) == VK_SUCCESS);
            } else if (t & 1) {
                assert(sync.submit(queue, 1, &info, VK_NULL_HANDLE) == VK_SUCCESS);
            } else {
                // Existing cel sinks/batches take this same mutex directly.
                std::lock_guard<std::mutex> lock(sync.mutex());
                assert(vkQueueSubmit(queue, 1, &info, VK_NULL_HANDLE) == VK_SUCCESS);
            }
        }
    });
    for (auto& worker : workers) worker.join();
    assert(submissions == (threads - 1) * iterations && idles == iterations && active == 0);
    failSubmit = true; failIdle = true;
    assert(sync.submit(queue, 1, &info, VK_NULL_HANDLE) == VK_ERROR_DEVICE_LOST);
    assert(sync.waitDeviceIdle(device) == VK_ERROR_DEVICE_LOST);
    std::cout << "Vulkan queue external synchronization tests passed\n";
}
