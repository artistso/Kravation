#include "animation/cel_vulkan_stroke.h"
#include <array>
#include <cmath>
#include <new>

namespace animation {
CelPublishedStroke::CelPublishedStroke(CelGpuWorkspace& workspace, CelVulkanPublication& publication)
    : workspace_(workspace), use_(publication.lockForRecording()) {}
CelPublishedStroke::~CelPublishedStroke() {
    if (registered_ && !finished_) {
        if (!workspace_.finishGpuWrite(ticket_, false)) workspace_.markGpuUncertain();
    }
}
std::unique_ptr<CelPublishedStroke> CelPublishedStroke::record(CelGpuWorkspace& workspace,
    CelVulkanPublication& publication, VkDevice device, VkCommandBuffer cmd,
    VkPipeline pipeline, VkPipelineLayout layout, VkImageView strokeView,
    VkSampler sampler, VkImageLayout strokeLayout, const CelStrokeStyle& style,
    const CelStrokeTile* tiles, std::size_t count) {
    auto result = std::unique_ptr<CelPublishedStroke>(new (std::nothrow) CelPublishedStroke(workspace, publication));
    if (!result) return nullptr;
    if (!result->prepare(device, cmd, pipeline, layout, strokeView, sampler, strokeLayout, style, tiles, count)) return nullptr;
    return result;
}
bool CelPublishedStroke::prepare(VkDevice device, VkCommandBuffer cmd, VkPipeline pipeline,
    VkPipelineLayout layout, VkImageView strokeView, VkSampler sampler, VkImageLayout strokeLayout,
    const CelStrokeStyle& style, const CelStrokeTile* tiles, std::size_t count) {
    // Refusal happens before dirty registration and before any Vulkan commands.
    auto reject = [&] { use_.discard(); return false; };
    if (!device || !cmd || !pipeline || !layout || !strokeView || !sampler || !tiles || !count ||
        count > CelGpuWorkspace::kMaxDirtyTiles || !std::isfinite(style.opacity) || style.opacity < 0.f || style.opacity > 1.f ||
        (strokeLayout != VK_IMAGE_LAYOUT_GENERAL && strokeLayout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)) return reject();
    const auto info = use_.info();
    ResolvedCel active;
    if (!workspace_.usable() || !workspace_.activeCel(active) || !active.id ||
        info.track != workspace_.track() || info.frame != workspace_.frame() || info.cel != active.id ||
        info.width != workspace_.width() || info.height != workspace_.height()) return reject();
    const auto* images = use_.images();
    if (!images || !images->belongsToDevice(device)) return reject();
    // Sampling a published target as the stroke source while writing tiles is
    // invalid. Different views of the same image still require caller checks.
    for (std::size_t i = 0; i < images->size(); ++i)
        if (images->tiles()[i].view == strokeView) return reject();
    std::array<CelDirtyCoord, CelGpuWorkspace::kMaxDirtyTiles> coords{};
    std::array<VkImageView, CelGpuWorkspace::kMaxDirtyTiles> views{};
    for (std::size_t i = 0; i < count; ++i) {
        if (!tiles[i].descriptor || tiles[i].coord.x >= (info.width + TILE_SIZE - 1) / TILE_SIZE ||
            tiles[i].coord.y >= (info.height + TILE_SIZE - 1) / TILE_SIZE) return reject();
        for (std::size_t j = 0; j < i; ++j)
            if (tiles[i].coord == tiles[j].coord || tiles[i].descriptor == tiles[j].descriptor) return reject();
        const auto* tile = images->find(tiles[i].coord.x, tiles[i].coord.y);
        if (!tile || !tile->image || !tile->view) return reject();
        coords[i] = tiles[i].coord; views[i] = tile->view;
    }
    if (!workspace_.registerGpuWrite(coords.data(), count, ticket_)) return reject();
    registered_ = true;
    for (std::size_t i = 0; i < count; ++i) {
        VkDescriptorImageInfo imageInfo[] = {{VK_NULL_HANDLE, views[i], VK_IMAGE_LAYOUT_GENERAL},
                                             {sampler, strokeView, strokeLayout}};
        VkWriteDescriptorSet writes[2]{};
        for (unsigned j = 0; j < 2; ++j) {
            writes[j].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[j].dstSet = tiles[i].descriptor; writes[j].dstBinding = j; writes[j].descriptorCount = 1;
            writes[j].descriptorType = j ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            writes[j].pImageInfo = &imageInfo[j];
        }
        vkUpdateDescriptorSets(device, 2, writes, 0, nullptr);
        StrokeCommitPush push{static_cast<std::int32_t>(coords[i].x * TILE_SIZE),
            static_cast<std::int32_t>(coords[i].y * TILE_SIZE), static_cast<std::int32_t>(info.width),
            static_cast<std::int32_t>(info.height), style.alphaLock ? 1u : 0u, style.opacity, style.eraser ? 1u : 0u};
        if (!recordStrokeCommit(cmd, pipeline, layout, tiles[i].descriptor, push)) return false;
    }
    return true;
}
bool CelPublishedStroke::completeSubmission(bool submittedAndOrdered, std::uint64_t serial) noexcept {
    if (!registered_ || finished_) return false;
    const bool tracked = submittedAndOrdered && use_.submitted(serial);
    const bool gate = workspace_.finishGpuWrite(ticket_, tracked);
    if (!gate) workspace_.markGpuUncertain();
    finished_ = true;
    return tracked && gate;
}
} // namespace animation
