#include "animation/cel_vulkan_upload.h"
#include "layers/tile_types.h"

namespace animation {

bool recordVulkanCelUpload(VkCommandBuffer commandBuffer, VkBuffer staging,
    VkDeviceSize stagingBytes, std::uint32_t width, std::uint32_t height,
    const VulkanCelUploadTile* tiles, std::size_t count) noexcept {
    if (commandBuffer == VK_NULL_HANDLE || !width || !height || width > 16384 || height > 16384 ||
        count > kMaxVulkanCelUploadTiles || (count && (!tiles || staging == VK_NULL_HANDLE))) return false;
    if (!count) return true;
    const std::uint32_t tilesWide = (width + TILE_SIZE - 1) / TILE_SIZE;
    const std::uint32_t tilesHigh = (height + TILE_SIZE - 1) / TILE_SIZE;
    for (std::size_t i = 0; i < count; ++i) {
        const auto& tile = tiles[i];
        // Buffer offsets must be multiples of the RGBA16F texel size (8).
        if (tile.image == VK_NULL_HANDLE || tile.x >= tilesWide || tile.y >= tilesHigh ||
            tile.bufferOffset % 8 != 0 || tile.bufferOffset > stagingBytes ||
            TILE_BYTE_SIZE > stagingBytes - tile.bufferOffset) return false;
        for (std::size_t j = 0; j < i; ++j) {
            if (tiles[j].image == tile.image || (tiles[j].x == tile.x && tiles[j].y == tile.y)) return false;
        }
    }

    VkImageMemoryBarrier before[kMaxVulkanCelUploadTiles]{};
    VkImageMemoryBarrier after[kMaxVulkanCelUploadTiles]{};
    for (std::size_t i = 0; i < count; ++i) {
        before[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        before[i].srcAccessMask = 0;
        before[i].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        before[i].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        before[i].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        before[i].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        before[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        before[i].image = tiles[i].image;
        before[i].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        after[i] = before[i];
        after[i].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        after[i].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
            VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        after[i].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        after[i].newLayout = VK_IMAGE_LAYOUT_GENERAL;
    }
    VkBufferMemoryBarrier source{};
    source.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    source.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
    source.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    source.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    source.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    source.buffer = staging;
    source.offset = 0;
    source.size = VK_WHOLE_SIZE;
    vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 1, &source,
        static_cast<std::uint32_t>(count), before);
    for (std::size_t i = 0; i < count; ++i) {
        VkBufferImageCopy region{};
        region.bufferOffset = tiles[i].bufferOffset;
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {TILE_SIZE, TILE_SIZE, 1};
        vkCmdCopyBufferToImage(commandBuffer, staging, tiles[i].image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    }
    vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0, nullptr, 0, nullptr, static_cast<std::uint32_t>(count), after);
    return true;
}
} // namespace animation
