#include "layers/composite_tile_copy.h"
#include <cassert>
#include <cstdint>
#include <iostream>
#include <limits>
#include <type_traits>

template<class T> T handle(std::uintptr_t n) {
    if constexpr (std::is_pointer_v<T>) return reinterpret_cast<T>(n);
    else return static_cast<T>(n);
}
static int calls;
static VkImageCopy captured{};
extern "C" VKAPI_ATTR void VKAPI_CALL vkCmdCopyImage(VkCommandBuffer cmd, VkImage src, VkImageLayout srcLayout,
    VkImage dst, VkImageLayout dstLayout, uint32_t count, const VkImageCopy* regions) {
    assert(cmd == handle<VkCommandBuffer>(1) && src == handle<VkImage>(2) && dst == handle<VkImage>(3));
    assert(srcLayout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL && dstLayout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL && count == 1);
    captured = regions[0]; ++calls;
}
int main() {
    const auto cmd = handle<VkCommandBuffer>(1); const auto src = handle<VkImage>(2); const auto dst = handle<VkImage>(3);
    assert(recordCompositeTileCopy(cmd, src, dst, 259, 258, 0, 0));
    assert(calls == 1 && captured.dstOffset.x == 0 && captured.dstOffset.y == 0 && captured.extent.width == 256 && captured.extent.height == 256);
    assert(captured.srcSubresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT && captured.dstSubresource.layerCount == 1);
    assert(recordCompositeTileCopy(cmd, src, dst, 259, 258, 1, 1));
    assert(calls == 2 && captured.dstOffset.x == 256 && captured.dstOffset.y == 256 && captured.extent.width == 3 && captured.extent.height == 2);
    assert(recordCompositeTileCopy(cmd, src, dst, 259, 258, -1, -1));
    assert(calls == 3 && captured.dstOffset.x == 0 && captured.dstOffset.y == 0);
    assert(!recordCompositeTileCopy(cmd, src, dst, 259, 258, 2, 0));
    assert(!recordCompositeTileCopy(cmd, src, dst, 259, 258, 0, 2));
    assert(!recordCompositeTileCopy(cmd, src, dst, 0, 258, 0, 0));
    assert(!recordCompositeTileCopy(cmd, src, dst, 259, 258, std::numeric_limits<int32_t>::max(), 0));
    assert(calls == 3);
    std::cout << "composite tile copy tests passed\n";
}
