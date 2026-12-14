#pragma once
#include "animation/cel_vulkan_upload.h"
#include <array>
#include <cstddef>
#include <cstdint>

namespace animation {

// Owns a completed set of private images. The caller MUST wait for all GPU
// consumers of these images before reset/destruction and must keep VkDevice
// alive longer than this object. No automatic renderer publication is implied.
class CelVulkanImageSet {
public:
    struct Tile {
        std::uint32_t x = 0, y = 0;
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
    };
    CelVulkanImageSet() = default;
    ~CelVulkanImageSet() { reset(); }
    CelVulkanImageSet(const CelVulkanImageSet&) = delete;
    CelVulkanImageSet& operator=(const CelVulkanImageSet&) = delete;
    bool vacant() const { return device_ == VK_NULL_HANDLE; }
    bool belongsToDevice(VkDevice device) const { return device != VK_NULL_HANDLE && device_ == device; }
    std::size_t size() const { return count_; }
    const Tile* tiles() const { return tiles_.data(); }
    // Borrowed only: do not free through the painting tile pool. The owner and
    // all views must remain alive until every GPU consumer finishes.
    const Tile* find(std::uint32_t x, std::uint32_t y) const noexcept;
    void reset() noexcept;
    // Transfers ownership only. Neither set is destroyed or synchronized.
    void swap(CelVulkanImageSet& other) noexcept;
private:
    friend class CelVulkanUploadBatch;
    VkDevice device_ = VK_NULL_HANDLE;
    VkDeviceMemory memory_ = VK_NULL_HANDLE;
    std::size_t count_ = 0;
    std::array<Tile, kMaxVulkanCelUploadTiles> tiles_{};
};

// Experimental single-use upload owner. It allocates at most one device-memory
// slab and one host-coherent staging allocation for up to 64 private tiles.
// Staging, submission, and fence completion are separate; take() succeeds only
// after the upload fence signals. It does not make any images visible.
//
// This class is NOT internally synchronized. The caller must keep device and
// physical device alive, serialize access to the supplied queue, supply a queue
// from the given graphics+compute family, and not use it on a touch thread.
// Destroying a pending batch blocks until its fence completes (or device loss),
// so shutdown must happen off latency-sensitive threads. Device loss is not
// recovered here. An unexpected wait failure deliberately leaks resources
// rather than freeing memory the GPU might still use.
class CelVulkanUploadBatch {
public:
    CelVulkanUploadBatch() = default;
    ~CelVulkanUploadBatch();
    CelVulkanUploadBatch(const CelVulkanUploadBatch&) = delete;
    CelVulkanUploadBatch& operator=(const CelVulkanUploadBatch&) = delete;

    VkResult initialize(VkPhysicalDevice physical, VkDevice device, std::uint32_t family,
        std::uint32_t width, std::uint32_t height, std::size_t count, VkDeviceSize deviceBudget) noexcept;
    bool stage(std::uint32_t x, std::uint32_t y, const void* rgba16f, std::size_t bytes) noexcept;
    // The caller must externally synchronize access to queue during this call.
    VkResult submit(VkQueue queue) noexcept;
    VkResult poll() noexcept;
    VkResult wait(std::uint64_t timeoutNanoseconds) noexcept;
    bool take(CelVulkanImageSet& out) noexcept;

private:
    enum class State { Empty, Building, Pending, Complete, Failed, Lost, Taken };
    void cleanup() noexcept;
    State state_ = State::Empty;
    VkDevice device_ = VK_NULL_HANDLE;
    std::uint32_t width_ = 0, height_ = 0;
    std::size_t count_ = 0, staged_ = 0;
    VkBuffer staging_ = VK_NULL_HANDLE;
    VkDeviceMemory stagingMemory_ = VK_NULL_HANDLE, imageMemory_ = VK_NULL_HANDLE;
    void* mapped_ = nullptr;
    VkCommandPool pool_ = VK_NULL_HANDLE;
    VkCommandBuffer command_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;
    std::array<VulkanCelUploadTile, kMaxVulkanCelUploadTiles> tiles_{};
    std::array<VkImageView, kMaxVulkanCelUploadTiles> views_{};
};
} // namespace animation
