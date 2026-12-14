#pragma once

#include <vulkan/vulkan.h>
#include <cstddef>
#include <cstdint>

namespace animation {

// A single full, uncompressed 256x256 RGBA16F tile at the given staging offset.
// The destination must be a newly allocated, unused optimal-tiled 256x256
// VK_FORMAT_R16G16B16A16_SFLOAT image with TRANSFER_DST and STORAGE usage.
struct VulkanCelUploadTile {
    std::uint32_t x, y;
    VkImage image;
    VkDeviceSize bufferOffset;
};

// Records an all-or-nothing *command list* for a private cel. This is not a
// submission or a renderer adapter. The caller owns a recording primary command
// buffer, a transfer-capable graphics/compute queue, a transfer-src buffer and
// fresh destination images. Host writes must be complete and non-coherent
// memory flushed before submission. The buffer and images must not be reused or
// freed until the submission fence signals. The caller owns image allocation,
// command-buffer lifetime, failure recovery, external synchronization and the
// eventual atomic swap of the visible cel. A failed validation records no
// commands. Zero tiles is valid and records nothing. On success image layouts
// will be GENERAL after successful execution, not merely after recording.
constexpr std::size_t kMaxVulkanCelUploadTiles = 64;
bool recordVulkanCelUpload(VkCommandBuffer commandBuffer, VkBuffer staging,
    VkDeviceSize stagingBytes, std::uint32_t width, std::uint32_t height,
    const VulkanCelUploadTile* tiles, std::size_t tileCount) noexcept;

} // namespace animation
