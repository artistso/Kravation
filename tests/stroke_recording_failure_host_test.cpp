#include "layers/stroke_recording_failure.h"
#include "layers/gpu_completion_health.h"
#include <cassert>
#include <tuple>
#include <vector>

int main() {
    // Models the caller's fail-closed decisions around the actual helper, not
    // LayerDocument/JNI or Android driver execution.
    auto exercise = [](VkResult begin, VkResult allocation, VkResult end, int fd) {
        GpuCompletionHealth health;
        std::vector<int> closed;
        bool submitted = false, cleared = false, saved = false;
        auto check = [&](VkResult result) {
            return checkStrokeRecording(result, fd,
                [&](VkResult failure) { health.observe(failure); },
                [&](int ownedFd) { closed.push_back(ownedFd); });
        };
        if (check(begin) && check(allocation) && check(end)) {
            submitted = true;
        }
        if (health.healthy()) { cleared = true; saved = true; }
        return std::tuple{health.firstFailure(), closed, submitted, cleared, saved, fd};
    };
    {
        auto [failure, closed, submitted, cleared, saved, fd] = exercise(VK_ERROR_DEVICE_LOST, VK_SUCCESS, VK_SUCCESS, 0);
        assert(failure == VK_ERROR_DEVICE_LOST && closed == std::vector<int>{0} && fd == -1);
        assert(!submitted && !cleared && !saved);
    }
    {
        auto [failure, closed, submitted, cleared, saved, fd] = exercise(VK_SUCCESS, VK_ERROR_OUT_OF_POOL_MEMORY, VK_SUCCESS, 7);
        assert(failure == VK_ERROR_OUT_OF_POOL_MEMORY && closed == std::vector<int>{7} && fd == -1);
        assert(!submitted && !cleared && !saved);
    }
    {
        auto [failure, closed, submitted, cleared, saved, fd] = exercise(VK_SUCCESS, VK_SUCCESS, VK_ERROR_OUT_OF_HOST_MEMORY, -1);
        assert(failure == VK_ERROR_OUT_OF_HOST_MEMORY && closed.empty() && fd == -1);
        assert(!submitted && !cleared && !saved);
    }
    {
        auto [failure, closed, submitted, cleared, saved, fd] = exercise(VK_SUCCESS, VK_SUCCESS, VK_SUCCESS, 9);
        assert(failure == VK_SUCCESS && closed.empty() && fd == 9 && submitted && cleared && saved);
    }
}
