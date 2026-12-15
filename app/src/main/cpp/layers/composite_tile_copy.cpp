#include "layers/composite_tile_copy.h"
#include "layers/tile_types.h"
#include <algorithm>
#include <limits>

bool recordCompositeTileCopy(VkCommandBuffer cmd, VkImage source, VkImage canvas,
    std::uint32_t canvasWidth, std::uint32_t canvasHeight, std::int32_t tileX, std::int32_t tileY) noexcept {
    const std::uint64_t x = static_cast<std::uint64_t>(std::max(tileX, 0)) * TILE_SIZE;
    const std::uint64_t y = static_cast<std::uint64_t>(std::max(tileY, 0)) * TILE_SIZE;
    if (x >= canvasWidth || y >= canvasHeight || x > static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max()) ||
        y > static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max())) return false;
    const auto originX = static_cast<std::uint32_t>(x), originY = static_cast<std::uint32_t>(y);
    const auto width = std::min(TILE_SIZE, canvasWidth - originX);
    const auto height = std::min(TILE_SIZE, canvasHeight - originY);
    VkImageCopy region{};
    region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.dstOffset = {static_cast<std::int32_t>(originX), static_cast<std::int32_t>(originY), 0};
    region.extent = {width, height, 1};
    vkCmdCopyImage(cmd, source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   canvas, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    return true;
}
