#include "animation/cel_vulkan_readback.h"
#include "layers/tile_types.h"

namespace animation {
bool recordVulkanCelReadback(VkCommandBuffer cmd, VkBuffer dest, VkDeviceSize destBytes,
    std::uint32_t width, std::uint32_t height, const VulkanCelReadbackTile* tiles, std::size_t count) noexcept {
    if (cmd == VK_NULL_HANDLE || !width || !height || width > 16384 || height > 16384 ||
        count > kMaxVulkanCelReadbackTiles || (count && (!tiles || dest == VK_NULL_HANDLE))) return false;
    if (!count) return true;
    const auto cols = (width + TILE_SIZE - 1) / TILE_SIZE, rows = (height + TILE_SIZE - 1) / TILE_SIZE;
    for (std::size_t i = 0; i < count; ++i) {
        const auto& tile = tiles[i];
        if (tile.image == VK_NULL_HANDLE || tile.x >= cols || tile.y >= rows || tile.bufferOffset % 8 ||
            tile.bufferOffset > destBytes || TILE_BYTE_SIZE > destBytes - tile.bufferOffset) return false;
        for (std::size_t j = 0; j < i; ++j) {
            const auto& other = tiles[j];
            if (other.image == tile.image || (other.x == tile.x && other.y == tile.y)) return false;
            // Both offsets were validated, so these additions cannot overflow.
            if (tile.bufferOffset < other.bufferOffset + TILE_BYTE_SIZE &&
                other.bufferOffset < tile.bufferOffset + TILE_BYTE_SIZE) return false;
        }
    }
    VkImageMemoryBarrier images[kMaxVulkanCelReadbackTiles]{};
    for (std::size_t i = 0; i < count; ++i) {
        auto& b = images[i]; b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT; b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        b.oldLayout = b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = tiles[i].image; b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    }
    VkBufferMemoryBarrier buffer{}; buffer.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    buffer.srcAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_HOST_WRITE_BIT;
    buffer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    buffer.srcQueueFamilyIndex = buffer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    buffer.buffer = dest; buffer.size = VK_WHOLE_SIZE;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 1, &buffer, static_cast<std::uint32_t>(count), images);
    for (std::size_t i = 0; i < count; ++i) {
        VkBufferImageCopy region{}; region.bufferOffset = tiles[i].bufferOffset;
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; region.imageExtent = {TILE_SIZE, TILE_SIZE, 1};
        vkCmdCopyImageToBuffer(cmd, tiles[i].image, VK_IMAGE_LAYOUT_GENERAL, dest, 1, &region);
        images[i].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        images[i].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    }
    buffer.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; buffer.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &buffer,
        static_cast<std::uint32_t>(count), images);
    return true;
}
} // namespace animation
