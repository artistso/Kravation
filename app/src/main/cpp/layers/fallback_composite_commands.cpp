#include "layers/fallback_composite_commands.h"
void recordFallbackComposite(VkCommandBuffer cmd, VkPipeline pipeline, VkPipelineLayout layout,
                             VkDescriptorSet set, const FallbackCompositePush& push) noexcept {
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    vkCmdDispatch(cmd, 16, 16, 1);
}
