#pragma once
#include <vulkan/vulkan.h>
#include <cstddef>
#include <cstdint>

// Matches tile_composite_fallback.comp. The caller supplies valid descriptor
// bindings, layouts, resources and all GPU synchronization. This only records
// the existing production dispatch; it does not submit, wait or retain images.
struct FallbackCompositePush {
    std::uint32_t blendMode;
    float opacity;
    std::uint32_t isClippingMask;
    std::uint32_t hasMask;
};
static_assert(sizeof(FallbackCompositePush) == 16);
static_assert(offsetof(FallbackCompositePush, opacity) == 4 &&
              offsetof(FallbackCompositePush, isClippingMask) == 8 && offsetof(FallbackCompositePush, hasMask) == 12);
void recordFallbackComposite(VkCommandBuffer cmd, VkPipeline pipeline, VkPipelineLayout layout,
                             VkDescriptorSet set, const FallbackCompositePush& push) noexcept;
