#include "layers/layer_document.h"

#include "core/vulkan_context.h"

#include <android/log.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "KravationEffects", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "KravationEffects", __VA_ARGS__)

namespace {

constexpr float kPi = 3.14159265358979323846f;

struct AdjustPush {
    int32_t tileOriginX;
    int32_t tileOriginY;
    int32_t canvasW;
    int32_t canvasH;
    float invCanvasW;
    float invCanvasH;
    uint32_t filterMode;
    uint32_t useCurvesLut;
    float hueShiftRad;
    float saturationDelta;
    float brightnessDelta;
    float halftoneCellPx;
    float aberrationOffsetX;
    float aberrationOffsetY;
};
static_assert(sizeof(AdjustPush) == 56, "AdjustPush must match layer_adjustments.comp");

struct BlurPush {
    int32_t tileOriginX;
    int32_t tileOriginY;
    int32_t canvasW;
    int32_t canvasH;
    int32_t radius;
    float sigma;
    int32_t isVerticalPass;
    int32_t stridePx;
};
static_assert(sizeof(BlurPush) == 32, "BlurPush must match tile_gaussian_blur.comp");

struct LiquifyPush {
    int32_t tileOriginX;
    int32_t tileOriginY;
    int32_t canvasW;
    int32_t canvasH;
    float invCanvasW;
    float invCanvasH;
};
static_assert(sizeof(LiquifyPush) == 24, "LiquifyPush must match tile_liquify.comp");

void effectMemoryBarrier(
    VkCommandBuffer cmd,
    VkAccessFlags srcAccess,
    VkAccessFlags dstAccess,
    VkPipelineStageFlags srcStage,
    VkPipelineStageFlags dstStage
) {
    VkMemoryBarrier barrier = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = srcAccess,
        .dstAccessMask = dstAccess,
    };
    vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 1, &barrier, 0, nullptr, 0, nullptr);
}

// Evaluate smooth cubic Bezier tone curve through 4 control points.
float evalCurve4(float x, const float y[4]) {
    const float t = std::clamp(x, 0.0f, 1.0f);
    const float u = 1.0f - t;
    const float v = u * u * u * y[0] +
                    3.0f * u * u * t * y[1] +
                    3.0f * u * t * t * y[2] +
                    t * t * t * y[3];
    return std::clamp(v, 0.0f, 1.0f);
}

struct TileCoordLess {
    bool operator()(const TileCoord& a, const TileCoord& b) const {
        if (a.ty != b.ty) return a.ty < b.ty;
        return a.tx < b.tx;
    }
};

} // namespace

const TileHandle* LayerDocument::resolveLayerTile(const SparseRasterLayer& layer, TileCoord coord) const {
    if (sessionActive_ && layer.layerId == sessionLayerId_) {
        auto pit = previewTiles_.find(coord);
        if (pit != previewTiles_.end()) {
            return &pit->second;
        }
    }
    auto it = layer.tiles.find(coord);
    if (it != layer.tiles.end()) {
        return &it->second;
    }
    return nullptr;
}

void LayerDocument::releaseEffectSessionGpu() {
    for (auto& entry : previewTiles_) {
        pool_.freeTile(entry.second);
    }
    previewTiles_.clear();
    destroyImage(sessionSrc_);
    destroyImage(sessionTemp_);
    destroyImage(dispGrid_);
    sessionActive_ = false;
    sessionLayerId_ = kNoLayerId;
}

bool LayerDocument::beginEffectSession(VulkanContext& vk) {
    if (!gpuReady_ || canvasW_ == 0 || canvasH_ == 0) return false;
    SparseRasterLayer* layer = selectedLayer();
    if (layer == nullptr) return false;

    if (sessionActive_) {
        cancelEffectSession(vk);
    }

    if (!beginGpu(vk)) return false;

    const VkImageUsageFlags srcUsage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!createImage2D(sessionSrc_, canvasW_, canvasH_, VK_FORMAT_R16G16B16A16_SFLOAT, srcUsage)) {
        LOGE("Failed to allocate effect session source image (%ux%u)", canvasW_, canvasH_);
        return false;
    }

    VkCommandBufferBeginInfo begin = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    if (vkBeginCommandBuffer(cmd_, &begin) != VK_SUCCESS) {
        destroyImage(sessionSrc_);
        return false;
    }

    transition(
        cmd_,
        sessionSrc_,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        0,
        VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT
    );
    VkClearColorValue zero{};
    VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cmd_, sessionSrc_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &range);

    effectMemoryBarrier(
        cmd_,
        VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT
    );

    // Zero-copy GPU snapshot of all occupied layer tiles into sessionSrc_.
    for (const auto& entry : layer->tiles) {
        const TileCoord coord = entry.first;
        const int32_t ox = coord.tx * static_cast<int32_t>(TILE_SIZE);
        const int32_t oy = coord.ty * static_cast<int32_t>(TILE_SIZE);
        if (ox >= static_cast<int32_t>(canvasW_) || oy >= static_cast<int32_t>(canvasH_) ||
            ox + static_cast<int32_t>(TILE_SIZE) <= 0 || oy + static_cast<int32_t>(TILE_SIZE) <= 0) {
            continue;
        }
        const uint32_t copyW = static_cast<uint32_t>(std::min<int32_t>(
            static_cast<int32_t>(TILE_SIZE),
            static_cast<int32_t>(canvasW_) - ox
        ));
        const uint32_t copyH = static_cast<uint32_t>(std::min<int32_t>(
            static_cast<int32_t>(TILE_SIZE),
            static_cast<int32_t>(canvasH_) - oy
        ));
        if (copyW == 0 || copyH == 0) continue;

        VkImageCopy region{};
        region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.dstOffset = {ox, oy, 0};
        region.extent = {copyW, copyH, 1};
        vkCmdCopyImage(
            cmd_,
            entry.second.image,
            VK_IMAGE_LAYOUT_GENERAL,
            sessionSrc_.image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            1,
            &region
        );
    }

    transition(
        cmd_,
        sessionSrc_,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_SHADER_READ_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
    );

    if (vkEndCommandBuffer(cmd_) != VK_SUCCESS) {
        destroyImage(sessionSrc_);
        return false;
    }

    VkSubmitInfo submitInfo = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1,
        .pCommandBuffers = &cmd_,
    };
    if (vk.queueSync.submit(vk.graphicsComputeQueue, 1, &submitInfo, fence_) != VK_SUCCESS) {
        destroyImage(sessionSrc_);
        return false;
    }
    submitted_ = true;
    vkWaitForFences(vk.device, 1, &fence_, VK_TRUE, UINT64_MAX);
    vkResetFences(vk.device, 1, &fence_);
    submitted_ = false;

    liquifyGrid_.initialize(0.0f, 0.0f, static_cast<float>(canvasW_), static_cast<float>(canvasH_), 24.0f);
    sessionActive_ = true;
    sessionLayerId_ = layer->layerId;
    LOGI("Effect session started on layer %u (%zu tiles)", sessionLayerId_, layer->tiles.size());
    return true;
}

bool LayerDocument::uploadCurvesLut(VulkanContext& /*vk*/, VkCommandBuffer cmd, const float curveY[4]) {
    if (curvesLut_.image == VK_NULL_HANDLE || stagingMapped_ == nullptr) return false;
    auto* dst = reinterpret_cast<uint16_t*>(stagingMapped_);
    for (uint32_t i = 0; i < 256u; ++i) {
        const float x = static_cast<float>(i) / 255.0f;
        const uint16_t idHalf = floatToHalf(x);
        const uint16_t masterHalf = floatToHalf(evalCurve4(x, curveY));
        dst[i * 4u + 0u] = idHalf;     // R channel identity
        dst[i * 4u + 1u] = idHalf;     // G channel identity
        dst[i * 4u + 2u] = idHalf;     // B channel identity
        dst[i * 4u + 3u] = masterHalf; // Master tone curve in .a
    }

    transition(
        cmd,
        curvesLut_,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        0,
        VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT
    );
    VkBufferImageCopy region{};
    region.bufferOffset = 0;
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {256u, 1u, 1u};
    vkCmdCopyBufferToImage(cmd, stagingBuffer_, curvesLut_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

    transition(
        cmd,
        curvesLut_,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_SHADER_READ_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
    );
    return true;
}

bool LayerDocument::uploadLiquifyDispGrid(VulkanContext& /*vk*/, VkCommandBuffer cmd) {
    if (liquifyGrid_.cols < 2 || liquifyGrid_.rows < 2 || stagingMapped_ == nullptr) return false;
    if (dispGrid_.image == VK_NULL_HANDLE ||
        dispGrid_.width != liquifyGrid_.cols ||
        dispGrid_.height != liquifyGrid_.rows) {
        if (!createImage2D(
                dispGrid_,
                liquifyGrid_.cols,
                liquifyGrid_.rows,
                VK_FORMAT_R16G16B16A16_SFLOAT,
                VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
            return false;
        }
    }

    auto* dst = reinterpret_cast<uint16_t*>(stagingMapped_);
    const size_t count = liquifyGrid_.vertices.size();
    for (size_t i = 0; i < count; ++i) {
        const LiquifyVertex& v = liquifyGrid_.vertices[i];
        dst[i * 4u + 0u] = floatToHalf(v.currentX - v.restX);
        dst[i * 4u + 1u] = floatToHalf(v.currentY - v.restY);
        dst[i * 4u + 2u] = 0u;
        dst[i * 4u + 3u] = 0u;
    }

    transition(
        cmd,
        dispGrid_,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        0,
        VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT
    );
    VkBufferImageCopy region{};
    region.bufferOffset = 0;
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {liquifyGrid_.cols, liquifyGrid_.rows, 1u};
    vkCmdCopyBufferToImage(cmd, stagingBuffer_, dispGrid_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

    transition(
        cmd,
        dispGrid_,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_SHADER_READ_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
    );
    return true;
}

void LayerDocument::dispatchFilterForTiles(
    VulkanContext& vk,
    VkCommandBuffer cmd,
    const FilterSessionParams& params,
    const std::vector<std::pair<TileCoord, TileHandle>>& targets
) {
    if (targets.empty() || sessionSrc_.view == VK_NULL_HANDLE) return;

    if (params.kind == 1u) {
        // Separable 2-pass Gaussian Blur
        if (blurPipe_ == VK_NULL_HANDLE) return;
        const float blurPx = std::clamp(params.blurRadiusPx, 0.0f, 128.0f);
        if (blurPx < 0.25f) {
            // Identity copy via HSB with zero deltas
            FilterSessionParams identity{};
            identity.kind = 0u;
            dispatchFilterForTiles(vk, cmd, identity, targets);
            return;
        }

        if (sessionTemp_.image == VK_NULL_HANDLE ||
            sessionTemp_.width != canvasW_ ||
            sessionTemp_.height != canvasH_) {
            if (!createImage2D(
                    sessionTemp_,
                    canvasW_,
                    canvasH_,
                    VK_FORMAT_R16G16B16A16_SFLOAT,
                    VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
                return;
            }
        }

        const int32_t stride = (blurPx > 64.0f) ? 2 : 1;
        const int32_t radius = std::clamp(static_cast<int32_t>(std::ceil(blurPx / static_cast<float>(stride))), 1, 64);
        const float sigma = std::max(blurPx / 3.0f, 0.5f);

        // Pass 1: Horizontal blur from sessionSrc_ -> sessionTemp_
        transition(
            cmd,
            sessionTemp_,
            VK_IMAGE_LAYOUT_GENERAL,
            0,
            VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
        );

        // Collect all unique tile rows we need horizontally blurred (including vertical halo neighbors)
        std::set<TileCoord, TileCoordLess> horizTiles;
        const int32_t maxTx = static_cast<int32_t>((canvasW_ + TILE_SIZE - 1u) / TILE_SIZE) - 1;
        const int32_t maxTy = static_cast<int32_t>((canvasH_ + TILE_SIZE - 1u) / TILE_SIZE) - 1;
        for (const auto& t : targets) {
            for (int32_t dy = -1; dy <= 1; ++dy) {
                const int32_t ny = t.first.ty + dy;
                if (ny >= 0 && ny <= maxTy && t.first.tx >= 0 && t.first.tx <= maxTx) {
                    horizTiles.insert({t.first.tx, ny});
                }
            }
        }

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, blurPipe_);
        VkDescriptorSet horizSet = allocateSet(blurLayout_);
        if (horizSet != VK_NULL_HANDLE) {
            VkDescriptorImageInfo srcInfo = {sampler_, sessionSrc_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkDescriptorImageInfo dstInfo = {VK_NULL_HANDLE, sessionTemp_.view, VK_IMAGE_LAYOUT_GENERAL};
            VkWriteDescriptorSet writes[2] = {};
            writes[0] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = horizSet, .dstBinding = 0,
                         .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &srcInfo};
            writes[1] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = horizSet, .dstBinding = 1,
                         .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &dstInfo};
            vkUpdateDescriptorSets(vk.device, 2, writes, 0, nullptr);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, blurPipeLayout_, 0, 1, &horizSet, 0, nullptr);

            for (TileCoord hc : horizTiles) {
                BlurPush push{
                    hc.tx * static_cast<int32_t>(TILE_SIZE),
                    hc.ty * static_cast<int32_t>(TILE_SIZE),
                    static_cast<int32_t>(canvasW_),
                    static_cast<int32_t>(canvasH_),
                    radius,
                    sigma,
                    0,
                    stride,
                };
                vkCmdPushConstants(cmd, blurPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
                vkCmdDispatch(cmd, 1, TILE_SIZE, 1);
            }
        }

        // Pass 2: Vertical blur from sessionTemp_ -> each target tile
        transition(
            cmd,
            sessionTemp_,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_ACCESS_SHADER_WRITE_BIT,
            VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
        );

        for (const auto& t : targets) {
            VkDescriptorSet vertSet = allocateSet(blurLayout_);
            if (vertSet == VK_NULL_HANDLE) continue;
            VkDescriptorImageInfo srcInfo = {sampler_, sessionTemp_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkDescriptorImageInfo dstInfo = {VK_NULL_HANDLE, t.second.view, VK_IMAGE_LAYOUT_GENERAL};
            VkWriteDescriptorSet writes[2] = {};
            writes[0] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = vertSet, .dstBinding = 0,
                         .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &srcInfo};
            writes[1] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = vertSet, .dstBinding = 1,
                         .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &dstInfo};
            vkUpdateDescriptorSets(vk.device, 2, writes, 0, nullptr);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, blurPipeLayout_, 0, 1, &vertSet, 0, nullptr);

            BlurPush push{
                t.first.tx * static_cast<int32_t>(TILE_SIZE),
                t.first.ty * static_cast<int32_t>(TILE_SIZE),
                static_cast<int32_t>(canvasW_),
                static_cast<int32_t>(canvasH_),
                radius,
                sigma,
                1,
                stride,
            };
            vkCmdPushConstants(cmd, blurPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
            vkCmdDispatch(cmd, 1, TILE_SIZE, 1);
        }
        return;
    }

    // HSB/Curves (kind=0), Halftone (kind=2), Chromatic Aberration (kind=3)
    if (adjustPipe_ == VK_NULL_HANDLE || curvesLut_.view == VK_NULL_HANDLE) return;
    if (curvesLut_.layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL || params.useCurves) {
        uploadCurvesLut(vk, cmd, params.curveY);
    }

    uint32_t shaderMode = 0u;
    if (params.kind == 2u) shaderMode = 1u;
    else if (params.kind == 3u) shaderMode = 2u;

    const float invW = 1.0f / static_cast<float>(std::max(1u, canvasW_));
    const float invH = 1.0f / static_cast<float>(std::max(1u, canvasH_));

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, adjustPipe_);
    for (const auto& t : targets) {
        VkDescriptorSet set = allocateSet(adjustLayout_);
        if (set == VK_NULL_HANDLE) continue;
        VkDescriptorImageInfo srcInfo = {linearSampler_, sessionSrc_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorImageInfo lutInfo = {linearSampler_, curvesLut_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorImageInfo dstInfo = {VK_NULL_HANDLE, t.second.view, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet writes[3] = {};
        writes[0] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0,
                     .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &srcInfo};
        writes[1] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 1,
                     .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &lutInfo};
        writes[2] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 2,
                     .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &dstInfo};
        vkUpdateDescriptorSets(vk.device, 3, writes, 0, nullptr);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, adjustPipeLayout_, 0, 1, &set, 0, nullptr);

        AdjustPush push{
            t.first.tx * static_cast<int32_t>(TILE_SIZE),
            t.first.ty * static_cast<int32_t>(TILE_SIZE),
            static_cast<int32_t>(canvasW_),
            static_cast<int32_t>(canvasH_),
            invW,
            invH,
            shaderMode,
            params.useCurves ? 1u : 0u,
            params.hueDeg * (kPi / 180.0f),
            std::clamp(params.saturation, -1.0f, 1.0f),
            std::clamp(params.brightness, -1.0f, 1.0f),
            std::clamp(params.halftoneCellPx, 4.0f, 48.0f),
            params.aberrationPx * invW,
            params.aberrationPx * 0.25f * invH,
        };
        vkCmdPushConstants(cmd, adjustPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        vkCmdDispatch(cmd, 32, 32, 1);
    }
}

void LayerDocument::dispatchLiquifyForTiles(
    VulkanContext& vk,
    VkCommandBuffer cmd,
    const std::vector<std::pair<TileCoord, TileHandle>>& targets
) {
    if (targets.empty() || liquifyPipe_ == VK_NULL_HANDLE ||
        sessionSrc_.view == VK_NULL_HANDLE || dispGrid_.view == VK_NULL_HANDLE) {
        return;
    }

    const float invW = 1.0f / static_cast<float>(std::max(1u, canvasW_));
    const float invH = 1.0f / static_cast<float>(std::max(1u, canvasH_));

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, liquifyPipe_);
    for (const auto& t : targets) {
        VkDescriptorSet set = allocateSet(liquifyLayout_);
        if (set == VK_NULL_HANDLE) continue;
        VkDescriptorImageInfo srcInfo = {sampler_, sessionSrc_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorImageInfo dispInfo = {linearSampler_, dispGrid_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorImageInfo dstInfo = {VK_NULL_HANDLE, t.second.view, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet writes[3] = {};
        writes[0] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0,
                     .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &srcInfo};
        writes[1] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 1,
                     .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &dispInfo};
        writes[2] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 2,
                     .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &dstInfo};
        vkUpdateDescriptorSets(vk.device, 3, writes, 0, nullptr);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, liquifyPipeLayout_, 0, 1, &set, 0, nullptr);

        LiquifyPush push{
            t.first.tx * static_cast<int32_t>(TILE_SIZE),
            t.first.ty * static_cast<int32_t>(TILE_SIZE),
            static_cast<int32_t>(canvasW_),
            static_cast<int32_t>(canvasH_),
            invW,
            invH,
        };
        vkCmdPushConstants(cmd, liquifyPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        vkCmdDispatch(cmd, 32, 32, 1);
    }
}

bool LayerDocument::updateFilterPreview(
    VulkanContext& vk,
    const FilterSessionParams& params,
    int32_t visMinTx,
    int32_t visMinTy,
    int32_t visMaxTx,
    int32_t visMaxTy
) {
    if (!gpuReady_) return false;
    if (!sessionActive_ && !beginEffectSession(vk)) return false;

    SparseRasterLayer* layer = findLayer(sessionLayerId_);
    if (layer == nullptr) return false;

    const int32_t maxTx = static_cast<int32_t>((canvasW_ + TILE_SIZE - 1u) / TILE_SIZE) - 1;
    const int32_t maxTy = static_cast<int32_t>((canvasH_ + TILE_SIZE - 1u) / TILE_SIZE) - 1;
    const int32_t pad = (params.kind == 1u || params.kind == 3u) ? 1 : 0;

    std::set<TileCoord, TileCoordLess> candidateSet;
    for (const auto& entry : layer->tiles) {
        for (int32_t dy = -pad; dy <= pad; ++dy) {
            for (int32_t dx = -pad; dx <= pad; ++dx) {
                const int32_t tx = entry.first.tx + dx;
                const int32_t ty = entry.first.ty + dy;
                if (tx < 0 || ty < 0 || tx > maxTx || ty > maxTy) continue;
                if (tx < visMinTx || tx > visMaxTx || ty < visMinTy || ty > visMaxTy) continue;
                candidateSet.insert({tx, ty});
            }
        }
    }
    if (candidateSet.empty()) return true;

    if (!beginGpu(vk)) return false;
    VkCommandBufferBeginInfo begin = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    if (vkBeginCommandBuffer(cmd_, &begin) != VK_SUCCESS) return false;

    std::vector<std::pair<TileCoord, TileHandle>> targets;
    targets.reserve(candidateSet.size());
    for (TileCoord coord : candidateSet) {
        auto pit = previewTiles_.find(coord);
        TileHandle handle{};
        if (pit != previewTiles_.end()) {
            handle = pit->second;
        } else {
            handle = pool_.allocateTile();
            if (!handle.valid()) continue;
            pool_.clearTile(cmd_, handle);
            previewTiles_.emplace(coord, handle);
        }
        targets.emplace_back(coord, handle);
        flattened_.erase(coord);
    }

    effectMemoryBarrier(
        cmd_,
        VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_SHADER_WRITE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
    );

    dispatchFilterForTiles(vk, cmd_, params, targets);

    if (vkEndCommandBuffer(cmd_) != VK_SUCCESS) return false;
    VkSubmitInfo submitInfo = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1,
        .pCommandBuffers = &cmd_,
    };
    if (vk.queueSync.submit(vk.graphicsComputeQueue, 1, &submitInfo, fence_) != VK_SUCCESS) return false;
    submitted_ = true;
    vkWaitForFences(vk.device, 1, &fence_, VK_TRUE, UINT64_MAX);
    vkResetFences(vk.device, 1, &fence_);
    submitted_ = false;
    return true;
}

bool LayerDocument::applyLiquifyStep(
    VulkanContext& vk,
    LiquifyMode mode,
    float brushX,
    float brushY,
    float deltaX,
    float deltaY,
    float radius,
    float strength,
    float distortion,
    int32_t visMinTx,
    int32_t visMinTy,
    int32_t visMaxTx,
    int32_t visMaxTy
) {
    if (!gpuReady_) return false;
    if (!sessionActive_ && !beginEffectSession(vk)) return false;

    liquifyGrid_.applyBrushStep(mode, brushX, brushY, deltaX, deltaY, radius, strength, distortion);

    const int32_t maxTx = static_cast<int32_t>((canvasW_ + TILE_SIZE - 1u) / TILE_SIZE) - 1;
    const int32_t maxTy = static_cast<int32_t>((canvasH_ + TILE_SIZE - 1u) / TILE_SIZE) - 1;
    const float expand = radius * 1.6f;
    const int32_t bMinTx = std::clamp(static_cast<int32_t>(std::floor((brushX - expand) / TILE_SIZE)), 0, maxTx);
    const int32_t bMaxTx = std::clamp(static_cast<int32_t>(std::floor((brushX + expand) / TILE_SIZE)), 0, maxTx);
    const int32_t bMinTy = std::clamp(static_cast<int32_t>(std::floor((brushY - expand) / TILE_SIZE)), 0, maxTy);
    const int32_t bMaxTy = std::clamp(static_cast<int32_t>(std::floor((brushY + expand) / TILE_SIZE)), 0, maxTy);

    const int32_t rMinTx = std::max(bMinTx, visMinTx);
    const int32_t rMaxTx = std::min(bMaxTx, visMaxTx);
    const int32_t rMinTy = std::max(bMinTy, visMinTy);
    const int32_t rMaxTy = std::min(bMaxTy, visMaxTy);
    if (rMinTx > rMaxTx || rMinTy > rMaxTy) return true;

    if (!beginGpu(vk)) return false;
    VkCommandBufferBeginInfo begin = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    if (vkBeginCommandBuffer(cmd_, &begin) != VK_SUCCESS) return false;

    if (!uploadLiquifyDispGrid(vk, cmd_)) {
        vkEndCommandBuffer(cmd_);
        return false;
    }

    std::vector<std::pair<TileCoord, TileHandle>> targets;
    for (int32_t ty = rMinTy; ty <= rMaxTy; ++ty) {
        for (int32_t tx = rMinTx; tx <= rMaxTx; ++tx) {
            TileCoord coord{tx, ty};
            auto pit = previewTiles_.find(coord);
            TileHandle handle{};
            if (pit != previewTiles_.end()) {
                handle = pit->second;
            } else {
                handle = pool_.allocateTile();
                if (!handle.valid()) continue;
                pool_.clearTile(cmd_, handle);
                previewTiles_.emplace(coord, handle);
            }
            targets.emplace_back(coord, handle);
            flattened_.erase(coord);
        }
    }

    effectMemoryBarrier(
        cmd_,
        VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_SHADER_WRITE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
    );

    dispatchLiquifyForTiles(vk, cmd_, targets);

    if (vkEndCommandBuffer(cmd_) != VK_SUCCESS) return false;
    VkSubmitInfo submitInfo = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1,
        .pCommandBuffers = &cmd_,
    };
    if (vk.queueSync.submit(vk.graphicsComputeQueue, 1, &submitInfo, fence_) != VK_SUCCESS) return false;
    submitted_ = true;
    vkWaitForFences(vk.device, 1, &fence_, VK_TRUE, UINT64_MAX);
    vkResetFences(vk.device, 1, &fence_);
    submitted_ = false;
    return true;
}

bool LayerDocument::resetLiquifyPreview(VulkanContext& vk) {
    if (!sessionActive_) return false;
    if (!beginGpu(vk)) return false;
    liquifyGrid_.reset();
    for (auto& entry : previewTiles_) {
        pool_.freeTile(entry.second);
    }
    previewTiles_.clear();
    invalidateFlattened();
    return true;
}

void LayerDocument::cancelEffectSession(VulkanContext& vk) {
    if (!sessionActive_) return;
    if (!beginGpu(vk)) return;
    releaseEffectSessionGpu();
    invalidateFlattened();
    LOGI("Effect session cancelled");
}

bool LayerDocument::commitEffectSession(VulkanContext& vk, bool isLiquify, const FilterSessionParams& params) {
    if (!gpuReady_ || !sessionActive_) return false;
    SparseRasterLayer* layer = findLayer(sessionLayerId_);
    if (layer == nullptr) {
        cancelEffectSession(vk);
        return false;
    }

    if (isLiquify && !liquifyGrid_.hasDisplacement()) {
        cancelEffectSession(vk);
        return true;
    }

    const int32_t maxTx = static_cast<int32_t>((canvasW_ + TILE_SIZE - 1u) / TILE_SIZE) - 1;
    const int32_t maxTy = static_cast<int32_t>((canvasH_ + TILE_SIZE - 1u) / TILE_SIZE) - 1;
    const int32_t pad = isLiquify ? 1 : ((params.kind == 1u || params.kind == 3u) ? 1 : 0);

    std::set<TileCoord, TileCoordLess> affected;
    for (const auto& entry : layer->tiles) {
        for (int32_t dy = -pad; dy <= pad; ++dy) {
            for (int32_t dx = -pad; dx <= pad; ++dx) {
                const int32_t tx = entry.first.tx + dx;
                const int32_t ty = entry.first.ty + dy;
                if (tx >= 0 && ty >= 0 && tx <= maxTx && ty <= maxTy) {
                    affected.insert({tx, ty});
                }
            }
        }
    }
    for (const auto& entry : previewTiles_) {
        affected.insert(entry.first);
    }

    if (affected.empty()) {
        cancelEffectSession(vk);
        return true;
    }

    if (!beginGpu(vk)) return false;

    // Free preview tiles first so the tile pool has full headroom for commit.
    for (auto& entry : previewTiles_) {
        pool_.freeTile(entry.second);
    }
    previewTiles_.clear();

    std::vector<PlannedTile> planned;
    planned.reserve(affected.size());
    for (TileCoord coord : affected) {
        PlannedTile item;
        item.coord = coord;
        auto it = layer->tiles.find(coord);
        if (it != layer->tiles.end()) {
            item.existedBefore = true;
            item.handle = it->second;
        } else {
            item.existedBefore = false;
        }
        planned.push_back(item);
    }

    const uint64_t serial = nextSerial_++;
    size_t snapshotEstimate = 0;
    for (const PlannedTile& item : planned) {
        snapshotEstimate += item.existedBefore ? 2u : 1u;
    }
    StrokeUndoCommand placeholder;
    placeholder.targetLayerId = layer->layerId;
    placeholder.serial = serial;
    placeholder.ready = false;
    placeholder.reservedBytes = snapshotEstimate * TILE_BYTE_SIZE;
    undo_.pushCommand(std::move(placeholder));
    ++generation_;

    size_t cursor = 0;
    bool firstBatch = true;
    while (cursor < planned.size()) {
        if (!firstBatch) {
            if (!beginGpu(vk)) return false;
        }
        firstBatch = false;

        // Reserve 1 snapshot slot if uploading dispGrid/curvesLut at staging offset 0.
        size_t snapshots = 1u;
        size_t end = cursor;
        while (end < planned.size()) {
            const size_t need = planned[end].existedBefore ? 2u : 1u;
            if (end > cursor && snapshots + need > kMaxSnapshots) break;
            snapshots += need;
            ++end;
        }
        const bool last = (end == planned.size());

        VkCommandBufferBeginInfo begin = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        };
        if (vkBeginCommandBuffer(cmd_, &begin) != VK_SUCCESS) {
            undo_.appendReadback(serial, {}, true);
            break;
        }

        if (isLiquify) {
            uploadLiquifyDispGrid(vk, cmd_);
        }

        std::vector<PlannedTile> batch;
        std::vector<std::pair<TileCoord, TileHandle>> targets;
        for (size_t i = cursor; i < end; ++i) {
            PlannedTile item = planned[i];
            if (!item.existedBefore) {
                item.handle = layer->getOrCreateTile(item.coord, pool_, cmd_);
            }
            if (!item.handle.valid()) continue;
            pool_.noteUse(item.handle, serial);
            batch.push_back(item);
            targets.emplace_back(item.coord, item.handle);
            flattened_.erase(item.coord);
        }

        // Snapshot BEFORE pixels (starting at slot 1 so slot 0 stays safe for small LUT/grid uploads)
        ReadbackJob job;
        job.serial = serial;
        job.layerId = layer->layerId;
        job.markReady = last;
        size_t stagingCursor = TILE_BYTE_SIZE;
        for (const PlannedTile& item : batch) {
            Snap snap;
            snap.coord = item.coord;
            snap.existedBefore = item.existedBefore;
            if (item.existedBefore && stagingCursor + TILE_BYTE_SIZE <= static_cast<size_t>(kMaxSnapshots) * TILE_BYTE_SIZE) {
                snap.beforeOff = stagingCursor;
                VkBufferImageCopy region{};
                region.bufferOffset = stagingCursor;
                region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                region.imageExtent = {TILE_SIZE, TILE_SIZE, 1};
                vkCmdCopyImageToBuffer(cmd_, item.handle.image, VK_IMAGE_LAYOUT_GENERAL, stagingBuffer_, 1, &region);
                stagingCursor += TILE_BYTE_SIZE;
            }
            job.snaps.push_back(snap);
        }

        effectMemoryBarrier(
            cmd_,
            VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
        );

        if (isLiquify) {
            dispatchLiquifyForTiles(vk, cmd_, targets);
        } else {
            dispatchFilterForTiles(vk, cmd_, params, targets);
        }

        effectMemoryBarrier(
            cmd_,
            VK_ACCESS_SHADER_WRITE_BIT,
            VK_ACCESS_TRANSFER_READ_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT
        );

        // Snapshot AFTER pixels
        for (size_t i = 0; i < batch.size(); ++i) {
            if (stagingCursor + TILE_BYTE_SIZE <= static_cast<size_t>(kMaxSnapshots) * TILE_BYTE_SIZE) {
                job.snaps[i].afterOff = stagingCursor;
                VkBufferImageCopy region{};
                region.bufferOffset = stagingCursor;
                region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                region.imageExtent = {TILE_SIZE, TILE_SIZE, 1};
                vkCmdCopyImageToBuffer(cmd_, batch[i].handle.image, VK_IMAGE_LAYOUT_GENERAL, stagingBuffer_, 1, &region);
                stagingCursor += TILE_BYTE_SIZE;
            }
        }

        if (vkEndCommandBuffer(cmd_) != VK_SUCCESS) {
            undo_.appendReadback(serial, {}, true);
            break;
        }

        submit(vk, cmd_, -1, true, std::move(job));
        cursor = end;
    }

    // Wait for readback completion before freeing sessionSrc_/sessionTemp_/dispGrid_.
    if (!beginGpu(vk)) return false;
    releaseEffectSessionGpu();
    invalidateFlattened();
    LOGI("Effect session committed (%s, %zu tiles)", isLiquify ? "liquify" : "filter", planned.size());
    return true;
}
