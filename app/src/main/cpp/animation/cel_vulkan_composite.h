#pragma once
#include "animation/cel_vulkan_publication.h"
#include "layers/fallback_composite_commands.h"
#include <memory>

namespace animation {
// Experimental *one tile* normal-blend compositor bridge. Uses the same
// command recorder and shader as the production fallback layer compositor.
// It binds the published cel view directly: no painting-layer pool ownership
// or transfer. Expected identity must describe the active publication. Caller
// reports ordered queue submission before releasing this scope; unreported or
// ambiguous submission marks publication unsafe and retains its images.
//
// Caller must serialize all workspace/selection changes, freeze or order cel
// writes, provide valid descriptors and scratch/clip views on the same device,
// and ensure that cel, scratch and clip images do not alias (different view
// handles alone are not proof). Caller handles clears, layouts, barriers,
// canvas copies, GLES/native fences,
// queue serialization, monotonically increasing serials, fence-based completion,
// and all resource/device lifetimes. The caller must discard the command buffer
// on failure, keep this scope until submit returns, then destroy it promptly to
// release the publication lock. This does not submit/wait or own GPU resources.
// It is not connected to Android, supports no mask or clipping and is not safe
// for user artwork; accidental bypass of these contracts is not detectable.
class CelPublishedComposite final {
public:
    static std::unique_ptr<CelPublishedComposite> record(CelVulkanPublication& publication,
        const CelUploadInfo& expected, std::uint32_t x, std::uint32_t y,
        VkDevice device, VkCommandBuffer cmd, VkPipeline pipeline, VkPipelineLayout layout,
        VkDescriptorSet descriptor, VkSampler sampler, VkImageView accumView, VkImageView clipView,
        float opacity);
    ~CelPublishedComposite() = default;
    CelPublishedComposite(const CelPublishedComposite&) = delete;
    CelPublishedComposite& operator=(const CelPublishedComposite&) = delete;
    // True certifies successfully submitted/ordered work on the publication's
    // queue. Fence completion must later back collectCompleted(). False/invalid
    // leaves the publication unsafe after scope destruction.
    bool completeSubmission(bool submittedAndOrdered, std::uint64_t serial) noexcept;
private:
    explicit CelPublishedComposite(CelVulkanPublication& publication);
    bool prepare(const CelUploadInfo& expected, std::uint32_t x, std::uint32_t y,
        VkDevice device, VkCommandBuffer cmd, VkPipeline pipeline, VkPipelineLayout layout,
        VkDescriptorSet descriptor, VkSampler sampler, VkImageView accumView, VkImageView clipView,
        float opacity);
    CelVulkanPublication::Use use_;
    bool recorded_ = false, finished_ = false;
};
} // namespace animation
