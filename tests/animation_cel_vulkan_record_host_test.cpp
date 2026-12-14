#include "animation/cel_vulkan_upload.h"
#include "animation/cel_vulkan_readback.h"
#include "layers/tile_types.h"
#include <cassert>
#include <cstdint>
#include <iostream>
#include <limits>
#include <type_traits>
#include <vector>

using namespace animation;
template <typename T> static T handle(std::uintptr_t n) {
    if constexpr (std::is_pointer_v<T>) return reinterpret_cast<T>(n);
    else return static_cast<T>(n);
}
struct BarrierCall {
    VkPipelineStageFlags src, dst;
    std::vector<VkImageMemoryBarrier> images;
    std::vector<VkBufferMemoryBarrier> buffers;
};
struct CopyCall { VkBuffer buffer; VkImage image; VkImageLayout layout; VkBufferImageCopy region; };
static std::vector<BarrierCall> barriers;
static std::vector<CopyCall> copies;
static std::vector<int> order;

extern "C" VKAPI_ATTR void VKAPI_CALL vkCmdPipelineBarrier(VkCommandBuffer, VkPipelineStageFlags src,
    VkPipelineStageFlags dst, VkDependencyFlags, uint32_t, const VkMemoryBarrier*, uint32_t buffersCount,
    const VkBufferMemoryBarrier* buffers, uint32_t imageCount, const VkImageMemoryBarrier* images) {
    BarrierCall call{src, dst, {}, {}};
    if (imageCount) call.images.assign(images, images + imageCount);
    if (buffersCount) call.buffers.assign(buffers, buffers + buffersCount);
    barriers.push_back(std::move(call)); order.push_back(1);
}
extern "C" VKAPI_ATTR void VKAPI_CALL vkCmdCopyBufferToImage(VkCommandBuffer, VkBuffer buffer, VkImage image,
    VkImageLayout layout, uint32_t count, const VkBufferImageCopy* regions) {
    assert(count == 1); copies.push_back({buffer, image, layout, regions[0]}); order.push_back(2);
}

extern "C" VKAPI_ATTR void VKAPI_CALL vkCmdCopyImageToBuffer(VkCommandBuffer, VkImage image, VkImageLayout layout,
    VkBuffer buffer, uint32_t count, const VkBufferImageCopy* regions) {
    assert(count == 1); copies.push_back({buffer, image, layout, regions[0]}); order.push_back(3);
}

int main() {
    const auto cmd = handle<VkCommandBuffer>(1);
    const auto buffer = handle<VkBuffer>(2);
    VulkanCelUploadTile tiles[] = {{0, 0, handle<VkImage>(10), 0},
                                   {1, 1, handle<VkImage>(11), TILE_BYTE_SIZE}};
    assert(recordVulkanCelUpload(cmd, buffer, 2 * TILE_BYTE_SIZE, 300, 300, tiles, 2));
    assert(order == std::vector<int>({1, 2, 2, 1}) && barriers.size() == 2 && copies.size() == 2);
    assert(barriers[0].src & VK_PIPELINE_STAGE_HOST_BIT);
    assert(barriers[0].dst == VK_PIPELINE_STAGE_TRANSFER_BIT);
    assert(barriers[0].buffers.size() == 1 && barriers[0].buffers[0].buffer == buffer);
    assert(barriers[0].buffers[0].srcAccessMask == VK_ACCESS_HOST_WRITE_BIT);
    assert(barriers[0].buffers[0].dstAccessMask == VK_ACCESS_TRANSFER_READ_BIT);
    assert(barriers[1].src == VK_PIPELINE_STAGE_TRANSFER_BIT);
    assert(barriers[1].dst & VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    for (int i = 0; i < 2; ++i) {
        const auto& b = barriers[0].images[i]; const auto& a = barriers[1].images[i];
        assert(b.image == tiles[i].image && b.oldLayout == VK_IMAGE_LAYOUT_UNDEFINED &&
            b.newLayout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL && b.dstAccessMask == VK_ACCESS_TRANSFER_WRITE_BIT);
        assert(b.srcQueueFamilyIndex == VK_QUEUE_FAMILY_IGNORED && b.dstQueueFamilyIndex == VK_QUEUE_FAMILY_IGNORED);
        assert(a.image == tiles[i].image && a.oldLayout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL &&
            a.newLayout == VK_IMAGE_LAYOUT_GENERAL && (a.dstAccessMask & VK_ACCESS_SHADER_READ_BIT));
        assert(copies[i].image == tiles[i].image && copies[i].buffer == buffer);
        assert(copies[i].layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        assert(copies[i].region.bufferOffset == tiles[i].bufferOffset && copies[i].region.imageExtent.width == 256 &&
            copies[i].region.imageExtent.height == 256 && copies[i].region.imageSubresource.layerCount == 1);
    }
    // Every rejected request, including a late invalid tile, records nothing.
    barriers.clear(); copies.clear(); order.clear();
    auto invalid = [&](VkCommandBuffer c, VkBuffer b, VkDeviceSize bytes, uint32_t w, uint32_t h,
                       const VulkanCelUploadTile* t, size_t n) {
        assert(!recordVulkanCelUpload(c, b, bytes, w, h, t, n));
        assert(order.empty() && barriers.empty() && copies.empty());
    };
    invalid(VK_NULL_HANDLE, buffer, 2 * TILE_BYTE_SIZE, 300, 300, tiles, 2);
    invalid(cmd, VK_NULL_HANDLE, 2 * TILE_BYTE_SIZE, 300, 300, tiles, 2);
    invalid(cmd, buffer, 2 * TILE_BYTE_SIZE, 0, 300, tiles, 2);
    invalid(cmd, buffer, 2 * TILE_BYTE_SIZE, 16385, 300, tiles, 2);
    invalid(cmd, buffer, 2 * TILE_BYTE_SIZE, 300, 300, nullptr, 2);
    invalid(cmd, buffer, 2 * TILE_BYTE_SIZE, 300, 300, tiles, 65);
    invalid(cmd, buffer, 2 * TILE_BYTE_SIZE - 1, 300, 300, tiles, 2);
    auto second = tiles[1];
    tiles[1].bufferOffset = std::numeric_limits<VkDeviceSize>::max() - 7;
    invalid(cmd, buffer, 2 * TILE_BYTE_SIZE, 300, 300, tiles, 2);
    tiles[1] = second; tiles[1].bufferOffset++;
    invalid(cmd, buffer, 2 * TILE_BYTE_SIZE + 8, 300, 300, tiles, 2);
    tiles[1] = second; tiles[1].x = 2;
    invalid(cmd, buffer, 2 * TILE_BYTE_SIZE, 300, 300, tiles, 2);
    tiles[1] = second; tiles[1].image = VK_NULL_HANDLE;
    invalid(cmd, buffer, 2 * TILE_BYTE_SIZE, 300, 300, tiles, 2);
    tiles[1] = second; tiles[1].image = tiles[0].image;
    invalid(cmd, buffer, 2 * TILE_BYTE_SIZE, 300, 300, tiles, 2);
    tiles[1] = second; tiles[1].x = 0; tiles[1].y = 0;
    invalid(cmd, buffer, 2 * TILE_BYTE_SIZE, 300, 300, tiles, 2);
    assert(recordVulkanCelUpload(cmd, VK_NULL_HANDLE, 0, 1, 1, nullptr, 0));
    assert(order.empty());
    // Reusing a staging offset for identical pixel data is valid.
    tiles[1] = second; tiles[1].bufferOffset = 0;
    assert(recordVulkanCelUpload(cmd, buffer, TILE_BYTE_SIZE, 300, 300, tiles, 2));
    assert(copies.size() == 2 && copies[1].region.bufferOffset == 0);
    barriers.clear(); copies.clear(); order.clear();
    VulkanCelReadbackTile readTiles[] = {{0, 0, handle<VkImage>(10), 0},
                                          {1, 1, handle<VkImage>(11), TILE_BYTE_SIZE}};
    assert(recordVulkanCelReadback(cmd, buffer, 2 * TILE_BYTE_SIZE, 300, 300, readTiles, 2));
    assert(order == std::vector<int>({1, 3, 3, 1}) && barriers.size() == 2 && copies.size() == 2);
    assert(barriers[0].images[0].oldLayout == VK_IMAGE_LAYOUT_GENERAL &&
        barriers[0].images[0].newLayout == VK_IMAGE_LAYOUT_GENERAL &&
        barriers[0].images[0].dstAccessMask == VK_ACCESS_TRANSFER_READ_BIT);
    assert(barriers[1].buffers[0].srcAccessMask == VK_ACCESS_TRANSFER_WRITE_BIT &&
        barriers[1].buffers[0].dstAccessMask == VK_ACCESS_HOST_READ_BIT);
    assert(copies[1].layout == VK_IMAGE_LAYOUT_GENERAL && copies[1].region.bufferOffset == TILE_BYTE_SIZE);
    barriers.clear(); copies.clear(); order.clear();
    auto invalidRead = [&](const VulkanCelReadbackTile* t, size_t n, VkDeviceSize size) {
        assert(!recordVulkanCelReadback(cmd, buffer, size, 300, 300, t, n));
        assert(order.empty());
    };
    invalidRead(readTiles, 65, 2 * TILE_BYTE_SIZE);
    invalidRead(nullptr, 2, 2 * TILE_BYTE_SIZE);
    invalidRead(readTiles, 2, 2 * TILE_BYTE_SIZE - 1);
    auto original = readTiles[1];
    readTiles[1].bufferOffset = 8; invalidRead(readTiles, 2, 2 * TILE_BYTE_SIZE);
    readTiles[1] = original; readTiles[1].bufferOffset++;
    invalidRead(readTiles, 2, 2 * TILE_BYTE_SIZE + 8);
    readTiles[1] = original; readTiles[1].image = readTiles[0].image;
    invalidRead(readTiles, 2, 2 * TILE_BYTE_SIZE);
    readTiles[1] = original; readTiles[1].x = 0; readTiles[1].y = 0;
    invalidRead(readTiles, 2, 2 * TILE_BYTE_SIZE);
    assert(recordVulkanCelReadback(cmd, VK_NULL_HANDLE, 0, 1, 1, nullptr, 0) && order.empty());
    std::cout << "animation cel Vulkan command tests passed\n";
}
