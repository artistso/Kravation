#pragma once
#include "animation/cel_vulkan_readback.h"
#include <array>

namespace animation {

// Single-use, off-thread readback owner for borrowed 256x256 RGBA16F images.
// Owns its coherent staging memory, command pool and fence, but NOT source
// images. The caller MUST keep every source image, its device, and all memory
// and views backing it alive until the fence is known to have completed. Caller
// must freeze writes, serialize all users and queue submission, and ensure all
// prior GPU writes are ordered before this readback. No GLES/other-queue/device
// loss synchronization is provided. It does not talk to the workspace.
//
// pixels() is unavailable until poll()/wait() observes successful fence
// completion. If destruction finds pending work, it waits indefinitely off the
// render/input thread. On unexpected wait failure it leaks its GPU allocations
// rather than freeing potentially in-use memory; caller must also retain all
// borrowed images until actual completion is established. Device loss recovery
// and Android lifecycle handling are outside this experimental class.
class CelVulkanReadbackBatch {
public:
    struct Source { std::uint32_t x, y; VkImage image; };
    CelVulkanReadbackBatch() = default;
    ~CelVulkanReadbackBatch();
    CelVulkanReadbackBatch(const CelVulkanReadbackBatch&) = delete;
    CelVulkanReadbackBatch& operator=(const CelVulkanReadbackBatch&) = delete;
    // count is 1..64. stagingBudget covers the actual memory allocation, which
    // can be larger than count*TILE_BYTE_SIZE due to driver requirements.
    VkResult initialize(VkPhysicalDevice physical, VkDevice device, std::uint32_t family,
        std::uint32_t width, std::uint32_t height, const Source* sources,
        std::size_t count, VkDeviceSize stagingBudget) noexcept;
    // Caller must externally synchronize every submission to this queue.
    VkResult submit(VkQueue queue) noexcept;
    VkResult poll() noexcept;
    VkResult wait(std::uint64_t timeoutNanoseconds) noexcept;
    // Returns exactly TILE_BYTE_SIZE bytes, valid only until destruction, in
    // source order. Output is untouched if the batch is not complete.
    bool pixels(std::size_t index, const std::uint8_t*& out) const noexcept;
    std::size_t size() const noexcept { return count_; }
private:
    enum class State { Empty, Building, Pending, Complete, Failed, Lost };
    void cleanup() noexcept;
    State state_ = State::Empty;
    VkDevice device_ = VK_NULL_HANDLE;
    std::uint32_t width_ = 0, height_ = 0;
    std::size_t count_ = 0;
    VkBuffer buffer_ = VK_NULL_HANDLE;
    VkDeviceMemory memory_ = VK_NULL_HANDLE;
    void* mapped_ = nullptr;
    VkCommandPool pool_ = VK_NULL_HANDLE;
    VkCommandBuffer command_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;
    std::array<VulkanCelReadbackTile, kMaxVulkanCelReadbackTiles> tiles_{};
};
} // namespace animation
