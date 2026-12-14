#pragma once

#include "core/submit_fence_state.h"
#include <android/asset_manager.h>
#include <vulkan/vulkan.h>
#include <cstdint>

class VulkanContext;
struct SharedStrokeSurface;

class VulkanStrokeCompositor {
private:
    VkRenderPass renderPass_ = VK_NULL_HANDLE;
    VkSampler linearSampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout descSetLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool descPool_ = VK_NULL_HANDLE;
    VkDescriptorSet descSet_ = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;

    VkCommandBuffer cmdBuf_ = VK_NULL_HANDLE;
    VkFence submitFence_ = VK_NULL_HANDLE;
    SubmitFenceState submission_;
    bool retireSubmission(VkDevice device);

    VkFramebuffer cachedFramebuffer_ = VK_NULL_HANDLE;
    VkImageView cachedCanvasView_ = VK_NULL_HANDLE;
    VkImageView cachedStrokeView_ = VK_NULL_HANDLE;
    uint32_t cachedWidth_ = 0;
    uint32_t cachedHeight_ = 0;

    bool ensureTargetsBound(
        VkDevice device,
        const SharedStrokeSurface& activeStroke,
        const SharedStrokeSurface& committedCanvas
    );

public:
    // Distinguish an unsafe handoff from -1 (no fd / already completed).
    static constexpr int kInteropFailure = -2;
    bool initialize(const VulkanContext& vkCtx, AAssetManager* assetManager);
    bool isReady() const { return pipeline_ != VK_NULL_HANDLE; }
    // False means GPU use could not be retired; borrowed images must stay alive.
    bool invalidateCachedFramebuffers(VkDevice device);

    // Zero-copy Vulkan compositing pass: waits on OpenGL ES `eglFenceFd`, blends `activeStroke`
    // (RGBA16F premultiplied) onto `committedCanvas`, and returns an exported Android sync FD
    // (-1 only after successful synchronous completion, kInteropFailure on
    // detected errors). A returned fd transfers to the caller.
    // `masterOpacity` is applied once so overlapping stamps cannot build past the brush opacity.
    int commitStroke(
        VulkanContext& vkCtx,
        SharedStrokeSurface& activeStroke,
        SharedStrokeSurface& committedCanvas,
        float masterOpacity,
        int eglFenceFd
    );

    // Clears `committedCanvas` to transparent RGBA16F (0,0,0,0) in Vulkan and returns sync FD.
    int clearCanvas(
        VulkanContext& vkCtx,
        SharedStrokeSurface& committedCanvas,
        int eglFenceFd = -1
    );

    void destroy(VkDevice device);
};
