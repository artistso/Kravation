#pragma once
#include <vulkan/vulkan.h>
#include <cstddef>
#include <cstdint>

namespace animation {
struct VulkanCelReadbackTile {
    std::uint32_t x, y;
    VkImage image;
    VkDeviceSize bufferOffset;
};
constexpr std::size_t kMaxVulkanCelReadbackTiles = 64;
// Records a GPU-to-buffer copy for complete RGBA16F sparse tiles, with a
// transfer-to-host barrier. No submission, wait, memory invalidation, image
// ownership or storage writes happen here. The caller must serialize all image
// writers/readers, use a graphics/compute/transfer-capable queue, keep images
// and destination alive through a successfully completed fence, and invalidate
// noncoherent mapped memory after completion (with required atom alignment).
// The caller must not access the destination from the host while GPU work is
// in flight and must synchronize any prior GPU use, including other queues. Sources must be 256x256 RGBA16F transfer-source
// images already in GENERAL. Dest must be a transfer-dst buffer with no other
// in-flight users. Rejected inputs record no commands; layouts remain GENERAL.
bool recordVulkanCelReadback(VkCommandBuffer command, VkBuffer dest, VkDeviceSize destBytes,
    std::uint32_t width, std::uint32_t height, const VulkanCelReadbackTile* tiles, std::size_t count) noexcept;
} // namespace animation
