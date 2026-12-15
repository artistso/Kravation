#include "animation/cel_vulkan_composite.h"
#include "layers/tile_types.h"
#include <cmath>
#include <new>

namespace animation {
CelPublishedComposite::CelPublishedComposite(CelVulkanPublication& publication)
    : use_(publication.lockForRecording()) {}
std::unique_ptr<CelPublishedComposite> CelPublishedComposite::record(CelVulkanPublication& publication,
    const CelUploadInfo& expected, std::uint32_t x, std::uint32_t y,
    VkDevice device, VkCommandBuffer cmd, VkPipeline pipeline, VkPipelineLayout layout,
    VkDescriptorSet descriptor, VkSampler sampler, VkImageView accumView, VkImageView clipView, float opacity) {
    auto result = std::unique_ptr<CelPublishedComposite>(new (std::nothrow) CelPublishedComposite(publication));
    if (!result) return nullptr;
    if (!result->prepare(expected, x, y, device, cmd, pipeline, layout, descriptor, sampler, accumView, clipView, opacity)) return nullptr;
    return result;
}
bool CelPublishedComposite::prepare(const CelUploadInfo& expected, std::uint32_t x, std::uint32_t y,
    VkDevice device, VkCommandBuffer cmd, VkPipeline pipeline, VkPipelineLayout layout,
    VkDescriptorSet descriptor, VkSampler sampler, VkImageView accumView, VkImageView clipView, float opacity) {
    auto reject = [&] { use_.discard(); return false; };
    if (!device || !cmd || !pipeline || !layout || !descriptor || !sampler || !accumView || !clipView ||
        !std::isfinite(opacity) || opacity < 0.f || opacity > 1.f) return reject();
    const auto info = use_.info();
    if (!expected.track || !expected.cel || !expected.width || !expected.height ||
        info.track != expected.track || info.frame != expected.frame || info.cel != expected.cel ||
        info.width != expected.width || info.height != expected.height || info.tileCount != expected.tileCount ||
        x >= (info.width + TILE_SIZE - 1) / TILE_SIZE || y >= (info.height + TILE_SIZE - 1) / TILE_SIZE) return reject();
    const auto* images = use_.images();
    if (!images || !images->belongsToDevice(device)) return reject();
    const auto* tile = images->find(x, y);
    if (!tile || !tile->image || !tile->view || tile->view == accumView || tile->view == clipView || accumView == clipView) return reject();
    VkDescriptorImageInfo infos[] = {{sampler, tile->view, VK_IMAGE_LAYOUT_GENERAL},
        {sampler, tile->view, VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, accumView, VK_IMAGE_LAYOUT_GENERAL},
        {VK_NULL_HANDLE, clipView, VK_IMAGE_LAYOUT_GENERAL}};
    VkWriteDescriptorSet writes[4]{};
    for (unsigned i = 0; i < 4; ++i) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; writes[i].dstSet = descriptor;
        writes[i].dstBinding = i; writes[i].descriptorCount = 1;
        writes[i].descriptorType = i < 2 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        writes[i].pImageInfo = &infos[i];
    }
    vkUpdateDescriptorSets(device, 4, writes, 0, nullptr);
    recordFallbackComposite(cmd, pipeline, layout, descriptor, {0, opacity, 0, 0});
    recorded_ = true;
    return true;
}
bool CelPublishedComposite::completeSubmission(bool submittedAndOrdered, std::uint64_t serial) noexcept {
    if (!recorded_ || finished_) return false;
    finished_ = true;
    return submittedAndOrdered && use_.submitted(serial);
}
} // namespace animation
