#pragma once
#include <vulkan/vulkan.h>
#include <cstdint>
#include <cstddef>

// Matches shaders/stroke_commit.comp exactly. This describes a complete
// 256x256 tile and the origin within the (possibly larger) stroke surface.
struct StrokeCommitPush {
    std::int32_t originX, originY;
    std::int32_t canvasWidth, canvasHeight;
    std::uint32_t alphaLock;
    float opacity;
    std::uint32_t eraser;
};
static_assert(sizeof(StrokeCommitPush) == 28);
static_assert(offsetof(StrokeCommitPush, alphaLock) == 16 &&
              offsetof(StrokeCommitPush, opacity) == 20 && offsetof(StrokeCommitPush, eraser) == 24);

// Record the production stroke-commit dispatch. Descriptor set binding 0 must
// be the target RGBA16F storage tile in GENERAL; binding 1 must be the sampled
// stroke surface. The caller owns all descriptors/images, performs layout and
// queue-family transitions, establishes dependencies and keeps resources alive
// until the GPU is finished. Rejected arguments record no commands. This does
// not allocate, submit, wait, handle GLES fences, or save artwork.
bool recordStrokeCommit(VkCommandBuffer cmd, VkPipeline pipeline, VkPipelineLayout layout,
                        VkDescriptorSet set, const StrokeCommitPush& push) noexcept;
