#pragma once
#include "animation/cel_gpu_workspace.h"
#include "animation/cel_vulkan_publication.h"
#include "layers/stroke_commit_commands.h"
#include <memory>

namespace animation {
struct CelStrokeTile { CelDirtyCoord coord; VkDescriptorSet descriptor = VK_NULL_HANDLE; };
struct CelStrokeStyle { bool alphaLock = false; float opacity = 1.f; bool eraser = false; };

// Experimental recording scope for existing, published cel tiles. It validates
// identity, registers every tile with the GPU save gate, binds descriptors to
// those actual image views, and records the production shader dispatches. The
// caller must keep this object alive until submission outcome is reported and
// immediately destroy it afterwards, releasing the publication lock. A lost,
// failed, ambiguous or unreported submit freezes the workspace and marks the
// publication unsafe; do not publish/save or free resources until recovered.
//
// The caller must serialize workspace access, register ALL writes (including
// extra commands) through the same gate, and provide valid command buffer,
// pipeline, descriptor layouts/sets, sampler and stroke image on the same
// device. Stroke input must not alias any published image, even via a different
// view. Sets must not be in flight and remain alive until GPU completion.
// Caller handles image layouts, barriers, GLES fences, queue synchronization,
// serial assignment and device/surface lifetimes. Must discard/reset command
// buffer on failed begin; no GPU commands may be submitted without this scope.
// This does not allocate missing tiles, implement undo, or connect to Android.
class CelPublishedStroke final {
public:
    static std::unique_ptr<CelPublishedStroke> record(CelGpuWorkspace& workspace,
        CelVulkanPublication& publication, VkDevice device, VkCommandBuffer cmd,
        VkPipeline pipeline, VkPipelineLayout layout, VkImageView strokeView,
        VkSampler sampler, VkImageLayout strokeLayout, const CelStrokeStyle& style,
        const CelStrokeTile* tiles, std::size_t count);
    ~CelPublishedStroke();
    CelPublishedStroke(const CelPublishedStroke&) = delete;
    CelPublishedStroke& operator=(const CelPublishedStroke&) = delete;
    // True only after this command buffer was successfully submitted on the
    // publication's ordered queue, with all dependencies established. Serial
    // must increase across ALL publication submissions, and fence completion
    // must later back publication.collectCompleted(). False/invalid is fatal to
    // this experimental session. This function does not submit or wait.
    bool completeSubmission(bool submittedAndOrdered, std::uint64_t serial) noexcept;
private:
    CelPublishedStroke(CelGpuWorkspace& workspace, CelVulkanPublication& publication);
    bool prepare(VkDevice device, VkCommandBuffer cmd, VkPipeline pipeline, VkPipelineLayout layout,
        VkImageView strokeView, VkSampler sampler, VkImageLayout strokeLayout,
        const CelStrokeStyle& style, const CelStrokeTile* tiles, std::size_t count);
    CelGpuWorkspace& workspace_;
    CelVulkanPublication::Use use_;
    CelGpuWorkspace::WriteTicket ticket_{};
    bool registered_ = false, finished_ = false;
};
} // namespace animation
