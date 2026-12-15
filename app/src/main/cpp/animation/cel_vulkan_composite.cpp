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
    const Tile tile{x, y, descriptor, accumView, clipView};
    return recordTiles(publication, expected, std::span<const Tile>(&tile, 1), device, cmd, pipeline, layout, sampler, opacity);
}
std::unique_ptr<CelPublishedComposite> CelPublishedComposite::recordTiles(CelVulkanPublication& publication,
    const CelUploadInfo& expected, std::span<const Tile> tiles,
    VkDevice device, VkCommandBuffer cmd, VkPipeline pipeline, VkPipelineLayout layout,
    VkSampler sampler, float opacity) {
    auto result = std::unique_ptr<CelPublishedComposite>(new (std::nothrow) CelPublishedComposite(publication));
    if (!result) return nullptr;
    if (!result->prepare(expected, tiles, device, cmd, pipeline, layout, sampler, opacity)) return nullptr;
    return result;
}
bool CelPublishedComposite::prepare(const CelUploadInfo& expected, std::span<const Tile> tiles,
    VkDevice device, VkCommandBuffer cmd, VkPipeline pipeline, VkPipelineLayout layout,
    VkSampler sampler, float opacity) {
    auto reject = [&] { use_.discard(); return false; };
    if (!device || !cmd || !pipeline || !layout || !sampler || tiles.empty() ||
        tiles.size() > kMaxVulkanCelUploadTiles || !std::isfinite(opacity) || opacity < 0.f || opacity > 1.f) return reject();
    const auto info = use_.info();
    if (!expected.track || !expected.cel || !expected.width || !expected.height ||
        info.track != expected.track || info.frame != expected.frame || info.cel != expected.cel ||
        info.width != expected.width || info.height != expected.height || info.tileCount != expected.tileCount) return reject();
    const auto* images = use_.images();
    if (!images || !images->belongsToDevice(device)) return reject();
    // No descriptor writes or dispatches occur until every tile passes. Different
    // view handles cannot prove non-aliasing; that remains the caller's duty.
    for (std::size_t i = 0; i < tiles.size(); ++i) {
        const auto& t = tiles[i];
        if (!t.descriptor || !t.accumView || !t.clipView || t.accumView == t.clipView ||
            t.x >= (info.width + TILE_SIZE - 1) / TILE_SIZE || t.y >= (info.height + TILE_SIZE - 1) / TILE_SIZE) return reject();
        const auto* image = images->find(t.x, t.y);
        if (!image || !image->image || !image->view) return reject();
        for (std::size_t k = 0; k < images->size(); ++k) {
            if (images->tiles()[k].view == t.accumView || images->tiles()[k].view == t.clipView) return reject();
        }
        for (std::size_t j = 0; j < i; ++j) {
            const auto& other = tiles[j];
            if ((t.x == other.x && t.y == other.y) || t.descriptor == other.descriptor ||
                t.accumView == other.accumView || t.accumView == other.clipView ||
                t.clipView == other.accumView || t.clipView == other.clipView) return reject();
        }
    }
    for (const auto& t : tiles) {
        const auto* tile = images->find(t.x, t.y);
        VkDescriptorImageInfo infos[] = {{sampler, tile->view, VK_IMAGE_LAYOUT_GENERAL},
            {sampler, tile->view, VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, t.accumView, VK_IMAGE_LAYOUT_GENERAL},
            {VK_NULL_HANDLE, t.clipView, VK_IMAGE_LAYOUT_GENERAL}};
        VkWriteDescriptorSet writes[4]{};
        for (unsigned i = 0; i < 4; ++i) {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; writes[i].dstSet = t.descriptor;
            writes[i].dstBinding = i; writes[i].descriptorCount = 1;
            writes[i].descriptorType = i < 2 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            writes[i].pImageInfo = &infos[i];
        }
        vkUpdateDescriptorSets(device, 4, writes, 0, nullptr);
        recordFallbackComposite(cmd, pipeline, layout, t.descriptor, {0, opacity, 0, 0});
    }
    recorded_ = true;
    return true;
}
bool CelPublishedComposite::completeSubmission(bool submittedAndOrdered, std::uint64_t serial) noexcept {
    if (!recorded_ || finished_) return false;
    finished_ = true;
    return submittedAndOrdered && use_.submitted(serial);
}
} // namespace animation
