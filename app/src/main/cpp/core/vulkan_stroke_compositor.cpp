#include "core/vulkan_stroke_compositor.h"
#include "core/vulkan_context.h"
#include "interop/ahb_interop.h"

#include "diag/diag_android.h"

#include <cstring>
#include <unistd.h>
#include <vector>

#define LOGI(...) KLOG_I("VulkanCompositor", __VA_ARGS__)
#define LOGE(...) KLOG_E("VulkanCompositor", __VA_ARGS__)

namespace {

VkShaderModule loadSpvShaderModule(VkDevice device, AAssetManager* mgr, const char* assetPath) {
    if (!mgr) {
        return VK_NULL_HANDLE;
    }
    AAsset* asset = AAssetManager_open(mgr, assetPath, AASSET_MODE_BUFFER);
    if (!asset) {
        LOGE("Failed to open SPIR-V asset: %s", assetPath);
        return VK_NULL_HANDLE;
    }

    off_t byteLength = AAsset_getLength(asset);
    if (byteLength <= 0 || (byteLength % 4) != 0) {
        LOGE("Invalid SPIR-V size (%ld) for %s", static_cast<long>(byteLength), assetPath);
        AAsset_close(asset);
        return VK_NULL_HANDLE;
    }

    std::vector<uint32_t> code(static_cast<size_t>(byteLength) / sizeof(uint32_t));
    int readBytes = AAsset_read(asset, code.data(), static_cast<size_t>(byteLength));
    AAsset_close(asset);

    if (readBytes != byteLength) {
        LOGE("Short read loading SPIR-V asset: %s", assetPath);
        return VK_NULL_HANDLE;
    }

    VkShaderModuleCreateInfo createInfo = {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = static_cast<size_t>(byteLength),
        .pCode = code.data(),
    };

    VkShaderModule shaderModule = VK_NULL_HANDLE;
    if (vkCreateShaderModule(device, &createInfo, nullptr, &shaderModule) != VK_SUCCESS) {
        LOGE("vkCreateShaderModule failed for %s", assetPath);
        return VK_NULL_HANDLE;
    }
    return shaderModule;
}

} // namespace

bool VulkanStrokeCompositor::initialize(const VulkanContext& vkCtx, AAssetManager* assetManager) {
    if (pipeline_ != VK_NULL_HANDLE) {
        return true;
    }
    if (vkCtx.device == VK_NULL_HANDLE || !assetManager) {
        return false;
    }

    VkDevice device = vkCtx.device;

    // 1. Render pass preserving existing committedCanvas pixels and blending activeStroke on top
    VkAttachmentDescription colorAttachment = {
        .format = VK_FORMAT_R16G16B16A16_SFLOAT,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
    };

    VkAttachmentReference colorRef = {
        .attachment = 0,
        .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
    };

    VkSubpassDescription subpass = {
        .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .colorAttachmentCount = 1,
        .pColorAttachments = &colorRef,
    };

    VkSubpassDependency dep = {
        .srcSubpass = VK_SUBPASS_EXTERNAL,
        .dstSubpass = 0,
        .srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        .srcAccessMask = VK_ACCESS_SHADER_READ_BIT,
        .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
    };

    VkRenderPassCreateInfo rpInfo = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .attachmentCount = 1,
        .pAttachments = &colorAttachment,
        .subpassCount = 1,
        .pSubpasses = &subpass,
        .dependencyCount = 1,
        .pDependencies = &dep,
    };

    if (vkCreateRenderPass(device, &rpInfo, nullptr, &renderPass_) != VK_SUCCESS) {
        LOGE("vkCreateRenderPass failed");
        return false;
    }

    // 2. Linear clamp sampler & descriptor set for uActiveStrokeTex
    VkSamplerCreateInfo samplerInfo = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR,
        .minFilter = VK_FILTER_LINEAR,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .maxLod = 1.0f,
    };
    if (vkCreateSampler(device, &samplerInfo, nullptr, &linearSampler_) != VK_SUCCESS) {
        LOGE("vkCreateSampler failed");
        return false;
    }

    VkDescriptorSetLayoutBinding binding = {
        .binding = 0,
        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .descriptorCount = 1,
        .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
    };
    VkDescriptorSetLayoutCreateInfo dslInfo = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1,
        .pBindings = &binding,
    };
    if (vkCreateDescriptorSetLayout(device, &dslInfo, nullptr, &descSetLayout_) != VK_SUCCESS) {
        LOGE("vkCreateDescriptorSetLayout failed");
        return false;
    }

    VkDescriptorPoolSize poolSize = {
        .type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .descriptorCount = 1,
    };
    VkDescriptorPoolCreateInfo poolInfo = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1,
        .poolSizeCount = 1,
        .pPoolSizes = &poolSize,
    };
    if (vkCreateDescriptorPool(device, &poolInfo, nullptr, &descPool_) != VK_SUCCESS) {
        LOGE("vkCreateDescriptorPool failed");
        return false;
    }

    VkDescriptorSetAllocateInfo dsAlloc = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = descPool_,
        .descriptorSetCount = 1,
        .pSetLayouts = &descSetLayout_,
    };
    if (vkAllocateDescriptorSets(device, &dsAlloc, &descSet_) != VK_SUCCESS) {
        LOGE("vkAllocateDescriptorSets failed");
        return false;
    }

    VkPushConstantRange pushRange = {
        .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
        .offset = 0,
        .size = sizeof(float),
    };
    VkPipelineLayoutCreateInfo plInfo = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1,
        .pSetLayouts = &descSetLayout_,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &pushRange,
    };
    if (vkCreatePipelineLayout(device, &plInfo, nullptr, &pipelineLayout_) != VK_SUCCESS) {
        LOGE("vkCreatePipelineLayout failed");
        return false;
    }

    // 3. Load SPIR-V shaders validated & compiled by glslangValidator
    VkShaderModule vertMod = loadSpvShaderModule(device, assetManager, "shaders/vk_stroke_composite.vert.spv");
    VkShaderModule fragMod = loadSpvShaderModule(device, assetManager, "shaders/vk_stroke_composite.frag.spv");
    if (vertMod == VK_NULL_HANDLE || fragMod == VK_NULL_HANDLE) {
        if (vertMod != VK_NULL_HANDLE) vkDestroyShaderModule(device, vertMod, nullptr);
        if (fragMod != VK_NULL_HANDLE) vkDestroyShaderModule(device, fragMod, nullptr);
        return false;
    }

    VkPipelineShaderStageCreateInfo stages[2] = {
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_VERTEX_BIT,
            .module = vertMod,
            .pName = "main",
        },
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
            .module = fragMod,
            .pName = "main",
        },
    };

    VkPipelineVertexInputStateCreateInfo vertexInput = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
    };
    VkPipelineInputAssemblyStateCreateInfo inputAssembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
    };
    VkPipelineViewportStateCreateInfo viewportState = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1,
        .scissorCount = 1,
    };
    VkPipelineRasterizationStateCreateInfo rasterizer = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL,
        .cullMode = VK_CULL_MODE_NONE,
        .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
        .lineWidth = 1.0f,
    };
    VkPipelineMultisampleStateCreateInfo multisampling = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
    };

    // Premultiplied linear alpha blend: ONE, ONE_MINUS_SRC_ALPHA
    VkPipelineColorBlendAttachmentState blendAttachment = {
        .blendEnable = VK_TRUE,
        .srcColorBlendFactor = VK_BLEND_FACTOR_ONE,
        .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        .colorBlendOp = VK_BLEND_OP_ADD,
        .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
        .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        .alphaBlendOp = VK_BLEND_OP_ADD,
        .colorWriteMask = VK_COLOR_COMPONENT_R_BIT |
                          VK_COLOR_COMPONENT_G_BIT |
                          VK_COLOR_COMPONENT_B_BIT |
                          VK_COLOR_COMPONENT_A_BIT,
    };
    VkPipelineColorBlendStateCreateInfo colorBlending = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1,
        .pAttachments = &blendAttachment,
    };

    VkDynamicState dynStates[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dynamicState = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = 2,
        .pDynamicStates = dynStates,
    };

    VkGraphicsPipelineCreateInfo pipeInfo = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount = 2,
        .pStages = stages,
        .pVertexInputState = &vertexInput,
        .pInputAssemblyState = &inputAssembly,
        .pViewportState = &viewportState,
        .pRasterizationState = &rasterizer,
        .pMultisampleState = &multisampling,
        .pColorBlendState = &colorBlending,
        .pDynamicState = &dynamicState,
        .layout = pipelineLayout_,
        .renderPass = renderPass_,
        .subpass = 0,
    };

    VkResult pipeRes = vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pipeInfo, nullptr, &pipeline_);
    vkDestroyShaderModule(device, vertMod, nullptr);
    vkDestroyShaderModule(device, fragMod, nullptr);

    if (pipeRes != VK_SUCCESS) {
        LOGE("vkCreateGraphicsPipelines failed (%d)", static_cast<int>(pipeRes));
        return false;
    }

    // 4. Reusable primary command buffer & CPU submission fence
    VkCommandBufferAllocateInfo cmdAlloc = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = vkCtx.commandPool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1,
    };
    if (vkAllocateCommandBuffers(device, &cmdAlloc, &cmdBuf_) != VK_SUCCESS) {
        LOGE("vkAllocateCommandBuffers failed");
        return false;
    }

    VkFenceCreateInfo fenceInfo = {
        .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
        .flags = VK_FENCE_CREATE_SIGNALED_BIT,
    };
    if (vkCreateFence(device, &fenceInfo, nullptr, &submitFence_) != VK_SUCCESS) {
        LOGE("vkCreateFence failed");
        return false;
    }

    LOGI("VulkanStrokeCompositor SPIR-V pipeline ready");
    return true;
}

bool VulkanStrokeCompositor::retireSubmission(VkDevice device) {
    return submission_.retire([&] {
        return device != VK_NULL_HANDLE && submitFence_ != VK_NULL_HANDLE &&
            vkWaitForFences(device, 1, &submitFence_, VK_TRUE, UINT64_MAX) == VK_SUCCESS;
    });
}

bool VulkanStrokeCompositor::invalidateCachedFramebuffers(VkDevice device) {
    if (!retireSubmission(device)) return false;
    if (device != VK_NULL_HANDLE && cachedFramebuffer_ != VK_NULL_HANDLE) {
        vkDestroyFramebuffer(device, cachedFramebuffer_, nullptr);
    }
    cachedFramebuffer_ = VK_NULL_HANDLE;
    cachedCanvasView_ = VK_NULL_HANDLE;
    cachedStrokeView_ = VK_NULL_HANDLE;
    cachedWidth_ = 0;
    cachedHeight_ = 0;
    return true;
}

bool VulkanStrokeCompositor::ensureTargetsBound(
    VkDevice device,
    const SharedStrokeSurface& activeStroke,
    const SharedStrokeSurface& committedCanvas
) {
    if (activeStroke.vkImageView == VK_NULL_HANDLE || committedCanvas.vkImageView == VK_NULL_HANDLE) {
        return false;
    }

    if (cachedFramebuffer_ != VK_NULL_HANDLE &&
        cachedCanvasView_ == committedCanvas.vkImageView &&
        cachedWidth_ == committedCanvas.width &&
        cachedHeight_ == committedCanvas.height) {
        // Re-bind descriptor only if activeStroke view changed
        if (cachedStrokeView_ != activeStroke.vkImageView) {
            VkDescriptorImageInfo imgInfo = {
                .sampler = linearSampler_,
                .imageView = activeStroke.vkImageView,
                .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            };
            VkWriteDescriptorSet write = {
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = descSet_,
                .dstBinding = 0,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .pImageInfo = &imgInfo,
            };
            vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
            cachedStrokeView_ = activeStroke.vkImageView;
        }
        return true;
    }

    if (!invalidateCachedFramebuffers(device)) return false;

    VkFramebufferCreateInfo fbInfo = {
        .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        .renderPass = renderPass_,
        .attachmentCount = 1,
        .pAttachments = &committedCanvas.vkImageView,
        .width = committedCanvas.width,
        .height = committedCanvas.height,
        .layers = 1,
    };
    if (vkCreateFramebuffer(device, &fbInfo, nullptr, &cachedFramebuffer_) != VK_SUCCESS) {
        LOGE("vkCreateFramebuffer failed");
        return false;
    }

    VkDescriptorImageInfo imgInfo = {
        .sampler = linearSampler_,
        .imageView = activeStroke.vkImageView,
        .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
    };
    VkWriteDescriptorSet write = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .dstSet = descSet_,
        .dstBinding = 0,
        .descriptorCount = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .pImageInfo = &imgInfo,
    };
    vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);

    cachedCanvasView_ = committedCanvas.vkImageView;
    cachedStrokeView_ = activeStroke.vkImageView;
    cachedWidth_ = committedCanvas.width;
    cachedHeight_ = committedCanvas.height;
    return true;
}

int VulkanStrokeCompositor::commitStroke(
    VulkanContext& vkCtx,
    SharedStrokeSurface& activeStroke,
    SharedStrokeSurface& committedCanvas,
    float masterOpacity,
    int eglFenceFd
) {
    if (pipeline_ == VK_NULL_HANDLE || vkCtx.device == VK_NULL_HANDLE) {
        if (eglFenceFd >= 0) close(eglFenceFd);
        return kInteropFailure;
    }

    // Ensure previous submission using cmdBuf_ has retired before resetting.
    if (!retireSubmission(vkCtx.device)) {
        if (eglFenceFd >= 0) close(eglFenceFd);
        return kInteropFailure;
    }

    if (!ensureTargetsBound(vkCtx.device, activeStroke, committedCanvas)) {
        if (eglFenceFd >= 0) close(eglFenceFd);
        return kInteropFailure;
    }

    const auto imported = vkCtx.importEglFenceIntoSemaphore(eglFenceFd);
    if (imported == NativeFenceImport::Failed) return kInteropFailure;
    const bool hasWaitSem = imported == NativeFenceImport::SemaphoreWait;

    if (vkResetCommandBuffer(cmdBuf_, 0) != VK_SUCCESS) return kInteropFailure;

    VkCommandBufferBeginInfo beginInfo = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    if (vkBeginCommandBuffer(cmdBuf_, &beginInfo) != VK_SUCCESS) return kInteropFailure;

    uint32_t foreignFamily = vkCtx.hasForeignQueueFamily
        ? VK_QUEUE_FAMILY_FOREIGN_EXT
        : VK_QUEUE_FAMILY_IGNORED;
    uint32_t localFamily = vkCtx.hasForeignQueueFamily
        ? vkCtx.graphicsComputeQueueFamily
        : VK_QUEUE_FAMILY_IGNORED;

    // Acquire both AHardwareBuffers from OpenGL ES (preserving contents via GENERAL oldLayout)
    VkImageMemoryBarrier acquireBarriers[2] = {
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = 0,
            .dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
            .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            .srcQueueFamilyIndex = foreignFamily,
            .dstQueueFamilyIndex = localFamily,
            .image = activeStroke.vkImage,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
        },
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = 0,
            .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
            .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .srcQueueFamilyIndex = foreignFamily,
            .dstQueueFamilyIndex = localFamily,
            .image = committedCanvas.vkImage,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
        },
    };

    vkCmdPipelineBarrier(
        cmdBuf_,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        0,
        0, nullptr,
        0, nullptr,
        2, acquireBarriers
    );

    VkRenderPassBeginInfo rpBegin = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = renderPass_,
        .framebuffer = cachedFramebuffer_,
        .renderArea = { {0, 0}, {committedCanvas.width, committedCanvas.height} },
    };
    vkCmdBeginRenderPass(cmdBuf_, &rpBegin, VK_SUBPASS_CONTENTS_INLINE);

    VkViewport viewport = {
        .x = 0.0f,
        .y = 0.0f,
        .width = static_cast<float>(committedCanvas.width),
        .height = static_cast<float>(committedCanvas.height),
        .minDepth = 0.0f,
        .maxDepth = 1.0f,
    };
    VkRect2D scissor = {
        .offset = {0, 0},
        .extent = {committedCanvas.width, committedCanvas.height},
    };
    vkCmdSetViewport(cmdBuf_, 0, 1, &viewport);
    vkCmdSetScissor(cmdBuf_, 0, 1, &scissor);

    vkCmdBindPipeline(cmdBuf_, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
    vkCmdBindDescriptorSets(
        cmdBuf_,
        VK_PIPELINE_BIND_POINT_GRAPHICS,
        pipelineLayout_,
        0,
        1, &descSet_,
        0, nullptr
    );
    float isolateOpacity = masterOpacity;
    if (isolateOpacity < 0.0f) isolateOpacity = 0.0f;
    if (isolateOpacity > 1.0f) isolateOpacity = 1.0f;
    vkCmdPushConstants(
        cmdBuf_,
        pipelineLayout_,
        VK_SHADER_STAGE_FRAGMENT_BIT,
        0,
        sizeof(float),
        &isolateOpacity
    );
    vkCmdDraw(cmdBuf_, 3, 1, 0, 0);

    vkCmdEndRenderPass(cmdBuf_);

    // Release both AHardwareBuffers back to OpenGL ES foreign queue in GENERAL layout
    VkImageMemoryBarrier releaseBarriers[2] = {
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_SHADER_READ_BIT,
            .dstAccessMask = 0,
            .oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = localFamily,
            .dstQueueFamilyIndex = foreignFamily,
            .image = activeStroke.vkImage,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
        },
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            .dstAccessMask = 0,
            .oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = localFamily,
            .dstQueueFamilyIndex = foreignFamily,
            .image = committedCanvas.vkImage,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
        },
    };

    vkCmdPipelineBarrier(
        cmdBuf_,
        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
        0,
        0, nullptr,
        0, nullptr,
        2, releaseBarriers
    );

    if (vkEndCommandBuffer(cmdBuf_) != VK_SUCCESS) return kInteropFailure;

    VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo submitInfo = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .waitSemaphoreCount = hasWaitSem ? 1u : 0u,
        .pWaitSemaphores = hasWaitSem ? &vkCtx.strokeReadySemaphore : nullptr,
        .pWaitDstStageMask = hasWaitSem ? &waitStage : nullptr,
        .commandBufferCount = 1,
        .pCommandBuffers = &cmdBuf_,
        .signalSemaphoreCount = (vkCtx.commitDoneSemaphore != VK_NULL_HANDLE) ? 1u : 0u,
        .pSignalSemaphores = (vkCtx.commitDoneSemaphore != VK_NULL_HANDLE) ? &vkCtx.commitDoneSemaphore : nullptr,
    };

    if (vkResetFences(vkCtx.device, 1, &submitFence_) != VK_SUCCESS) return kInteropFailure;
    const VkResult submitted = vkCtx.queueSync.submit(vkCtx.graphicsComputeQueue, 1, &submitInfo, submitFence_);
    submission_.submitted(submitted == VK_SUCCESS);
    if (submitted != VK_SUCCESS) {
        LOGE("vkQueueSubmit failed in commitStroke (%d)", static_cast<int>(submitted));
        return kInteropFailure;
    }
    committedCanvas.vkInitializedLayout = true;
    int vkDoneFd = vkCtx.exportSemaphoreSyncFd(vkCtx.commitDoneSemaphore);
    if (vkDoneFd < 0 && !retireSubmission(vkCtx.device)) return kInteropFailure;
    return vkDoneFd;
}

int VulkanStrokeCompositor::clearCanvas(
    VulkanContext& vkCtx,
    SharedStrokeSurface& committedCanvas,
    int eglFenceFd
) {
    if (vkCtx.device == VK_NULL_HANDLE || committedCanvas.vkImage == VK_NULL_HANDLE) {
        if (eglFenceFd >= 0) close(eglFenceFd);
        return kInteropFailure;
    }

    if (!retireSubmission(vkCtx.device)) {
        if (eglFenceFd >= 0) close(eglFenceFd);
        return kInteropFailure;
    }
    const auto imported = vkCtx.importEglFenceIntoSemaphore(eglFenceFd);
    if (imported == NativeFenceImport::Failed) return kInteropFailure;
    const bool hasWaitSem = imported == NativeFenceImport::SemaphoreWait;

    if (vkResetCommandBuffer(cmdBuf_, 0) != VK_SUCCESS) return kInteropFailure;

    VkCommandBufferBeginInfo beginInfo = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    if (vkBeginCommandBuffer(cmdBuf_, &beginInfo) != VK_SUCCESS) return kInteropFailure;

    uint32_t foreignFamily = vkCtx.hasForeignQueueFamily
        ? VK_QUEUE_FAMILY_FOREIGN_EXT
        : VK_QUEUE_FAMILY_IGNORED;
    uint32_t localFamily = vkCtx.hasForeignQueueFamily
        ? vkCtx.graphicsComputeQueueFamily
        : VK_QUEUE_FAMILY_IGNORED;

    VkImageMemoryBarrier toClearBarrier = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = 0,
        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .srcQueueFamilyIndex = foreignFamily,
        .dstQueueFamilyIndex = localFamily,
        .image = committedCanvas.vkImage,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
    };
    vkCmdPipelineBarrier(
        cmdBuf_,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        0,
        0, nullptr,
        0, nullptr,
        1, &toClearBarrier
    );

    VkClearColorValue clearVal = {};
    VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    vkCmdClearColorImage(cmdBuf_, committedCanvas.vkImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clearVal, 1, &range);

    VkImageMemoryBarrier releaseBarrier = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = 0,
        .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = localFamily,
        .dstQueueFamilyIndex = foreignFamily,
        .image = committedCanvas.vkImage,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
    };
    vkCmdPipelineBarrier(
        cmdBuf_,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
        0,
        0, nullptr,
        0, nullptr,
        1, &releaseBarrier
    );

    if (vkEndCommandBuffer(cmdBuf_) != VK_SUCCESS) return kInteropFailure;

    VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo submitInfo = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .waitSemaphoreCount = hasWaitSem ? 1u : 0u,
        .pWaitSemaphores = hasWaitSem ? &vkCtx.strokeReadySemaphore : nullptr,
        .pWaitDstStageMask = hasWaitSem ? &waitStage : nullptr,
        .commandBufferCount = 1,
        .pCommandBuffers = &cmdBuf_,
        .signalSemaphoreCount = (vkCtx.commitDoneSemaphore != VK_NULL_HANDLE) ? 1u : 0u,
        .pSignalSemaphores = (vkCtx.commitDoneSemaphore != VK_NULL_HANDLE) ? &vkCtx.commitDoneSemaphore : nullptr,
    };

    if (vkResetFences(vkCtx.device, 1, &submitFence_) != VK_SUCCESS) return kInteropFailure;
    const VkResult submitted = vkCtx.queueSync.submit(vkCtx.graphicsComputeQueue, 1, &submitInfo, submitFence_);
    submission_.submitted(submitted == VK_SUCCESS);
    if (submitted != VK_SUCCESS) return kInteropFailure;
    committedCanvas.vkInitializedLayout = true;
    int vkDoneFd = vkCtx.exportSemaphoreSyncFd(vkCtx.commitDoneSemaphore);
    // Clear stays synchronous so later compositor work cannot sample mid-clear.
    if (!retireSubmission(vkCtx.device)) {
        if (vkDoneFd >= 0) close(vkDoneFd);
        return kInteropFailure;
    }
    return vkDoneFd;
}

void VulkanStrokeCompositor::destroy(VkDevice device) {
    if (device == VK_NULL_HANDLE) {
        return;
    }
    if (!invalidateCachedFramebuffers(device)) return;

    if (submitFence_ != VK_NULL_HANDLE) {
        vkDestroyFence(device, submitFence_, nullptr);
        submitFence_ = VK_NULL_HANDLE;
    }
    if (pipeline_ != VK_NULL_HANDLE) {
        vkDestroyPipeline(device, pipeline_, nullptr);
        pipeline_ = VK_NULL_HANDLE;
    }
    if (pipelineLayout_ != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(device, pipelineLayout_, nullptr);
        pipelineLayout_ = VK_NULL_HANDLE;
    }
    if (descPool_ != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(device, descPool_, nullptr);
        descPool_ = VK_NULL_HANDLE;
        descSet_ = VK_NULL_HANDLE;
    }
    if (descSetLayout_ != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(device, descSetLayout_, nullptr);
        descSetLayout_ = VK_NULL_HANDLE;
    }
    if (linearSampler_ != VK_NULL_HANDLE) {
        vkDestroySampler(device, linearSampler_, nullptr);
        linearSampler_ = VK_NULL_HANDLE;
    }
    if (renderPass_ != VK_NULL_HANDLE) {
        vkDestroyRenderPass(device, renderPass_, nullptr);
        renderPass_ = VK_NULL_HANDLE;
    }
    cmdBuf_ = VK_NULL_HANDLE;
}
