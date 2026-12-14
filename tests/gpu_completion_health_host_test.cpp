#include "layers/gpu_completion_health.h"
#include <cassert>
#include <iostream>
#include <thread>
#include <vector>

int main() {
    GpuCompletionHealth health;
    int reads = 0, failures = 0;
    auto read = [&] { ++reads; };
    auto fail = [&](VkResult result) { ++failures; health.observe(result); };
    assert(consumeCompletedReadback(health, VK_SUCCESS, true, read, fail));
    assert(reads == 1 && failures == 0 && health.healthy());
    assert(!consumeCompletedReadback(health, VK_TIMEOUT, true, read, fail));
    assert(reads == 1 && failures == 1 && health.firstFailure() == VK_TIMEOUT);
    assert(!consumeCompletedReadback(health, VK_SUCCESS, true, read, fail));
    assert(reads == 1 && !health.observe(VK_SUCCESS));
    assert(!health.observe(VK_ERROR_DEVICE_LOST) && health.firstFailure() == VK_TIMEOUT);
    GpuCompletionHealth missing;
    int mappedReads = 0;
    assert(!consumeCompletedReadback(missing, VK_SUCCESS, false, [&] { ++mappedReads; },
        [&](VkResult result) { assert(result == VK_ERROR_MEMORY_MAP_FAILED); missing.observe(result); }));
    assert(mappedReads == 0 && missing.firstFailure() == VK_ERROR_MEMORY_MAP_FAILED);
    // Multiple observers cannot clear a latched failure or race on the state.
    GpuCompletionHealth concurrent; std::vector<std::thread> workers;
    for (int i = 0; i < 8; ++i) workers.emplace_back([&, i] {
        for (int n = 0; n < 5000; ++n) concurrent.observe(i == 0 ? VK_ERROR_DEVICE_LOST : VK_SUCCESS);
    });
    for (auto& worker : workers) worker.join();
    assert(!concurrent.healthy() && concurrent.firstFailure() == VK_ERROR_DEVICE_LOST);
    std::cout << "GPU readback completion guard tests passed\n";
}
