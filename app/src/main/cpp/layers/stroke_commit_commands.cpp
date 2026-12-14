#include "layers/stroke_commit_commands.h"
#include <cmath>

bool recordStrokeCommit(VkCommandBuffer cmd, VkPipeline pipeline, VkPipelineLayout layout,
                        VkDescriptorSet set, const StrokeCommitPush& push) noexcept {
    if (cmd == VK_NULL_HANDLE || pipeline == VK_NULL_HANDLE || layout == VK_NULL_HANDLE || set == VK_NULL_HANDLE ||
        push.canvasWidth <= 0 || push.canvasHeight <= 0 || push.originX < 0 || push.originY < 0 ||
        push.originX >= push.canvasWidth || push.originY >= push.canvasHeight ||
        push.alphaLock > 1 || push.eraser > 1 || !std::isfinite(push.opacity) || push.opacity < 0.f || push.opacity > 1.f)
        return false;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    vkCmdDispatch(cmd, 32, 32, 1);
    return true;
}
