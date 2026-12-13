#include "layers/layer_document.h"

#include "core/vulkan_context.h"
#include "selection/sparse_mask_layer.h"

#include <android/asset_manager.h>
#include <android/log.h>

#include <algorithm>
#include <cstring>
#include <unistd.h>
#include <vector>

#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "KravationPhase5", __VA_ARGS__)
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "KravationPhase5", __VA_ARGS__)

namespace {

constexpr VkDeviceSize kMeshFloats = 96ull * 96ull * 4ull;

void memBarrier(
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

VkShaderModule loadSpv(VkDevice device, AAssetManager* mgr, const char* path) {
    if (mgr == nullptr) return VK_NULL_HANDLE;
    AAsset* asset = AAssetManager_open(mgr, path, AASSET_MODE_BUFFER);
    if (asset == nullptr) {
        LOGE("Missing SPIR-V %s", path);
        return VK_NULL_HANDLE;
    }
    const off_t bytes = AAsset_getLength(asset);
    if (bytes <= 0 || (bytes % 4) != 0) {
        AAsset_close(asset);
        return VK_NULL_HANDLE;
    }
    std::vector<uint32_t> code(static_cast<size_t>(bytes) / 4u);
    AAsset_read(asset, code.data(), static_cast<size_t>(bytes));
    AAsset_close(asset);
    VkShaderModuleCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = static_cast<size_t>(bytes),
        .pCode = code.data(),
    };
    VkShaderModule module = VK_NULL_HANDLE;
    if (vkCreateShaderModule(device, &info, nullptr, &module) != VK_SUCCESS) return VK_NULL_HANDLE;
    return module;
}

VkPipeline makeCompute(VkDevice device, VkShaderModule module, VkPipelineLayout layout) {
    VkPipelineShaderStageCreateInfo stage = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_COMPUTE_BIT,
        .module = module,
        .pName = "main",
    };
    VkComputePipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = stage,
        .layout = layout,
    };
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    return pipeline;
}

struct AdjustPush {
    int32_t originX;
    int32_t originY;
    int32_t canvasW;
    int32_t canvasH;
    uint32_t mode;
    uint32_t useSelection;
    float hueDeg;
    float saturation;
    float brightness;
    float curveShadows;
    float curveMids;
    float curveHighlights;
    float chromaPx;
    float halftoneCell;
};
static_assert(sizeof(AdjustPush) == 56, "AdjustPush must match layer_adjustments.comp");

struct BlurPush {
    int32_t originX;
    int32_t originY;
    int32_t radius;
    int32_t pass;
    float sigma;
    uint32_t useSelection;
    int32_t canvasW;
    int32_t canvasH;
};
static_assert(sizeof(BlurPush) == 32, "BlurPush must match tile_gaussian_blur.comp");

struct LiquifyPush {
    int32_t originX;
    int32_t originY;
    int32_t canvasW;
    int32_t canvasH;
    uint32_t gridW;
    uint32_t gridH;
    float meshOriginX;
    float meshOriginY;
    float cell;
    uint32_t useSelection;
};
static_assert(sizeof(LiquifyPush) == 40, "LiquifyPush must match liquify_warp.comp");

} // namespace

bool LayerDocument::submitAndWait(VulkanContext& vk) {
    ReadbackJob unused;
    const int fd = submit(vk, cmd_, -1, false, unused);
    if (fd >= 0) close(fd);
    if (!submitted_ || fence_ == VK_NULL_HANDLE) return false;
    vkWaitForFences(vk.device, 1, &fence_, VK_TRUE, UINT64_MAX);
    vkResetFences(vk.device, 1, &fence_);
    submitted_ = false;
    return true;
}

bool LayerDocument::createFormatted(GpuImage& image, VkFormat format, uint32_t width, uint32_t height, VkImageUsageFlags usage) {
    VkImageCreateInfo imageInfo = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = format,
        .extent = {width, height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (vkCreateImage(vk_->device, &imageInfo, nullptr, &image.image) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(vk_->device, image.image, &req);
    VkMemoryAllocateInfo alloc = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = req.size,
        .memoryTypeIndex = vk_->findMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
    };
    if (vkAllocateMemory(vk_->device, &alloc, nullptr, &image.memory) != VK_SUCCESS ||
        vkBindImageMemory(vk_->device, image.image, image.memory, 0) != VK_SUCCESS) {
        return false;
    }
    VkImageViewCreateInfo view = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = image.image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = format,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
    };
    image.layout = VK_IMAGE_LAYOUT_UNDEFINED;
    return vkCreateImageView(vk_->device, &view, nullptr, &image.view) == VK_SUCCESS;
}

void LayerDocument::destroyPhase5() {
    if (vk_ == nullptr || vk_->device == VK_NULL_HANDLE) {
        adjustReady_ = false;
        blurReady_ = false;
        liquifyReady_ = false;
        return;
    }
    VkDevice device = vk_->device;
    auto killPipe = [device](VkPipeline& pipeline, VkPipelineLayout& layout, VkDescriptorSetLayout& setLayout) {
        if (pipeline != VK_NULL_HANDLE) vkDestroyPipeline(device, pipeline, nullptr);
        if (layout != VK_NULL_HANDLE) vkDestroyPipelineLayout(device, layout, nullptr);
        if (setLayout != VK_NULL_HANDLE) vkDestroyDescriptorSetLayout(device, setLayout, nullptr);
        pipeline = VK_NULL_HANDLE;
        layout = VK_NULL_HANDLE;
        setLayout = VK_NULL_HANDLE;
    };
    killPipe(adjustPipe_, adjustPipeLayout_, adjustLayout_);
    killPipe(blurPipe_, blurPipeLayout_, blurLayout_);
    killPipe(liquifyPipe_, liquifyPipeLayout_, liquifyLayout_);
    if (meshMapped_ != nullptr && meshMemory_ != VK_NULL_HANDLE) {
        vkUnmapMemory(device, meshMemory_);
        meshMapped_ = nullptr;
    }
    if (meshBuffer_ != VK_NULL_HANDLE) vkDestroyBuffer(device, meshBuffer_, nullptr);
    if (meshMemory_ != VK_NULL_HANDLE) vkFreeMemory(device, meshMemory_, nullptr);
    meshBuffer_ = VK_NULL_HANDLE;
    meshMemory_ = VK_NULL_HANDLE;
    if (maskStaging_ != nullptr && maskStagingMemory_ != VK_NULL_HANDLE) {
        vkUnmapMemory(device, maskStagingMemory_);
        maskStaging_ = nullptr;
    }
    if (maskStagingBuffer_ != VK_NULL_HANDLE) vkDestroyBuffer(device, maskStagingBuffer_, nullptr);
    if (maskStagingMemory_ != VK_NULL_HANDLE) vkFreeMemory(device, maskStagingMemory_, nullptr);
    maskStagingBuffer_ = VK_NULL_HANDLE;
    maskStagingMemory_ = VK_NULL_HANDLE;
    maskStagingCapacity_ = 0;
    destroyImage(selectionTile_);
    destroyImage(selectionOne_);
    destroyImage(selectionNone_);
    destroyImage(transparentOne_);
    destroyImage(holdTile_);
    adjustReady_ = false;
    blurReady_ = false;
    liquifyReady_ = false;
}

bool LayerDocument::createPhase5Pipelines(AAssetManager* assets) {
    VkDevice device = vk_->device;
    const VkImageUsageFlags sampled =
        VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    const VkImageUsageFlags storage = sampled | VK_IMAGE_USAGE_STORAGE_BIT;
    if (!createFormatted(selectionTile_, VK_FORMAT_R8_UNORM, TILE_SIZE, TILE_SIZE, sampled) ||
        !createFormatted(selectionOne_, VK_FORMAT_R8_UNORM, 1, 1, sampled) ||
        !createFormatted(selectionNone_, VK_FORMAT_R8_UNORM, TILE_SIZE, TILE_SIZE, sampled) ||
        !createFormatted(transparentOne_, VK_FORMAT_R16G16B16A16_SFLOAT, 1, 1, storage) ||
        !createFormatted(holdTile_, VK_FORMAT_R16G16B16A16_SFLOAT, TILE_SIZE, TILE_SIZE, storage)) {
        return false;
    }

    auto hostBuffer = [&](VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer& buffer, VkDeviceMemory& memory, void*& mapped) {
        VkBufferCreateInfo bufferInfo = {
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = size,
            .usage = usage,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        };
        if (vkCreateBuffer(device, &bufferInfo, nullptr, &buffer) != VK_SUCCESS) return false;
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device, buffer, &req);
        VkMemoryAllocateInfo alloc = {
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .allocationSize = req.size,
            .memoryTypeIndex = vk_->findMemoryType(
                req.memoryTypeBits,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
            ),
        };
        if (vkAllocateMemory(device, &alloc, nullptr, &memory) != VK_SUCCESS ||
            vkBindBufferMemory(device, buffer, memory, 0) != VK_SUCCESS ||
            vkMapMemory(device, memory, 0, size, 0, &mapped) != VK_SUCCESS) {
            return false;
        }
        return true;
    };
    maskStagingCapacity_ = static_cast<size_t>(kMaxSnapshots) * TILE_SIZE * TILE_SIZE;
    void* maskVoid = nullptr;
    if (!hostBuffer(
            maskStagingCapacity_,
            VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
            maskStagingBuffer_,
            maskStagingMemory_,
            maskVoid)) {
        return false;
    }
    maskStaging_ = static_cast<uint8_t*>(maskVoid);
    void* meshVoid = nullptr;
    if (!hostBuffer(
            kMeshFloats * sizeof(float),
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
            meshBuffer_,
            meshMemory_,
            meshVoid)) {
        return false;
    }
    meshMapped_ = meshVoid;

    VkCommandBufferBeginInfo beginInfo = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    if (vkBeginCommandBuffer(cmd_, &beginInfo) != VK_SUCCESS) return false;
    auto clearImage = [&](GpuImage& image, float r, float g, float b, float a) {
        transition(cmd_, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkClearColorValue color{};
        color.float32[0] = r;
        color.float32[1] = g;
        color.float32[2] = b;
        color.float32[3] = a;
        VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cmd_, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &range);
        transition(cmd_, image, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    };
    clearImage(selectionOne_, 1.f, 1.f, 1.f, 1.f);
    clearImage(selectionTile_, 0.f, 0.f, 0.f, 1.f);
    clearImage(selectionNone_, 0.f, 0.f, 0.f, 1.f);
    clearImage(transparentOne_, 0.f, 0.f, 0.f, 0.f);
    clearImage(holdTile_, 0.f, 0.f, 0.f, 0.f);
    if (vkEndCommandBuffer(cmd_) != VK_SUCCESS || !submitAndWait(*vk_)) return false;

    auto makeLayout = [&](VkDescriptorSetLayoutBinding* bindings, uint32_t count, uint32_t pushBytes,
                          VkDescriptorSetLayout& setLayout, VkPipelineLayout& pipeLayout, VkPipeline& pipeline,
                          const char* spv) {
        VkDescriptorSetLayoutCreateInfo setInfo = {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount = count,
            .pBindings = bindings,
        };
        if (vkCreateDescriptorSetLayout(device, &setInfo, nullptr, &setLayout) != VK_SUCCESS) return false;
        VkPushConstantRange range = {VK_SHADER_STAGE_COMPUTE_BIT, 0, pushBytes};
        VkPipelineLayoutCreateInfo layoutInfo = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .setLayoutCount = 1,
            .pSetLayouts = &setLayout,
            .pushConstantRangeCount = 1,
            .pPushConstantRanges = &range,
        };
        if (vkCreatePipelineLayout(device, &layoutInfo, nullptr, &pipeLayout) != VK_SUCCESS) return false;
        VkShaderModule module = loadSpv(device, assets, spv);
        pipeline = makeCompute(device, module, pipeLayout);
        if (module != VK_NULL_HANDLE) vkDestroyShaderModule(device, module, nullptr);
        return pipeline != VK_NULL_HANDLE;
    };

    VkDescriptorSetLayoutBinding adjustBindings[3] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    };
    adjustReady_ = makeLayout(adjustBindings, 3, sizeof(AdjustPush), adjustLayout_, adjustPipeLayout_, adjustPipe_,
                              "shaders/layer_adjustments.comp.spv");

    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(vk_->physicalDevice, &props);
    const bool groupOk = props.limits.maxComputeWorkGroupInvocations >= 256 &&
                         props.limits.maxComputeWorkGroupSize[0] >= 256 &&
                         props.limits.maxComputeSharedMemorySize >= 320u * 16u;
    if (groupOk) {
        VkDescriptorSetLayoutBinding blurBindings[12];
        for (uint32_t i = 0; i < 11; ++i) {
            blurBindings[i] = {i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        }
        blurBindings[11] = {11, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        blurReady_ = makeLayout(blurBindings, 12, sizeof(BlurPush), blurLayout_, blurPipeLayout_, blurPipe_,
                                "shaders/tile_gaussian_blur.comp.spv");
    } else {
        LOGI("Gaussian blur pipeline skipped; workgroup limit %u", props.limits.maxComputeWorkGroupInvocations);
    }

    VkDescriptorSetLayoutBinding liquifyBindings[12];
    for (uint32_t i = 0; i < 10; ++i) {
        liquifyBindings[i] = {i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    }
    liquifyBindings[10] = {10, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    liquifyBindings[11] = {11, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    liquifyReady_ = makeLayout(liquifyBindings, 12, sizeof(LiquifyPush), liquifyLayout_, liquifyPipeLayout_, liquifyPipe_,
                               "shaders/liquify_warp.comp.spv");
    LOGI("Phase 5 GPU adjust=%d blur=%d liquify=%d", adjustReady_ ? 1 : 0, blurReady_ ? 1 : 0, liquifyReady_ ? 1 : 0);
    return selectionOne_.view != VK_NULL_HANDLE;
}

VkImageView LayerDocument::neighborView(const SparseRasterLayer& layer, TileCoord coord) const {
    auto it = layer.tiles.find(coord);
    if (it == layer.tiles.end() || it->second.view == VK_NULL_HANDLE) return transparentOne_.view;
    return it->second.view;
}

VkImageView LayerDocument::selectionViewFor(VkCommandBuffer cmd, TileCoord coord, uint32_t& useSelection) {
    useSelection = 0;
    if (selectionOne_.view == VK_NULL_HANDLE) return VK_NULL_HANDLE;
    if (strokeSelection_ == nullptr || !strokeSelection_->active() || maskStaging_ == nullptr) {
        return selectionOne_.view;
    }
    const size_t bytes = static_cast<size_t>(TILE_SIZE) * TILE_SIZE;
    const uint8_t* src = strokeSelection_->tileData(coord);
    // A missing sparse mask tile is unselected. Leaving the mask disabled would
    // bind the white fallback and let the shader rewrite the whole tile.
    if (src == nullptr || maskCursor_ + bytes > maskStagingCapacity_) {
        useSelection = 1;
        return selectionNone_.view;
    }
    std::memcpy(maskStaging_ + maskCursor_, src, bytes);
    transition(cmd, selectionTile_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
               VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy region{};
    region.bufferOffset = maskCursor_;
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {TILE_SIZE, TILE_SIZE, 1};
    vkCmdCopyBufferToImage(cmd, maskStagingBuffer_, selectionTile_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    transition(cmd, selectionTile_, VK_IMAGE_LAYOUT_GENERAL,
               VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
               VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    maskCursor_ += bytes;
    useSelection = 1;
    return selectionTile_.view;
}

bool LayerDocument::readExistingTiles(VulkanContext& vk, uint32_t layerId, std::vector<TileCoord>& coords, std::vector<uint8_t>& bytes) {
    coords.clear();
    bytes.clear();
    SparseRasterLayer* layer = findLayer(layerId);
    if (!gpuReady_ || layer == nullptr || stagingMapped_ == nullptr) return false;
    std::vector<TileCoord> all;
    all.reserve(layer->tiles.size());
    for (const auto& entry : layer->tiles) all.push_back(entry.first);
    size_t cursor = 0;
    while (cursor < all.size()) {
        beginGpu(vk);
        VkCommandBufferBeginInfo begin = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        };
        if (vkBeginCommandBuffer(cmd_, &begin) != VK_SUCCESS) return false;
        memBarrier(cmd_, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        std::vector<TileCoord> batch;
        while (cursor < all.size() && batch.size() < kMaxSnapshots) {
            auto it = layer->tiles.find(all[cursor]);
            if (it != layer->tiles.end()) {
                VkBufferImageCopy region{};
                region.bufferOffset = batch.size() * TILE_BYTE_SIZE;
                region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                region.imageExtent = {TILE_SIZE, TILE_SIZE, 1};
                vkCmdCopyImageToBuffer(cmd_, it->second.image, VK_IMAGE_LAYOUT_GENERAL, stagingBuffer_, 1, &region);
                batch.push_back(all[cursor]);
            }
            ++cursor;
        }
        if (vkEndCommandBuffer(cmd_) != VK_SUCCESS || !submitAndWait(vk)) return false;
        for (size_t i = 0; i < batch.size(); ++i) {
            coords.push_back(batch[i]);
            const uint8_t* src = stagingMapped_ + i * TILE_BYTE_SIZE;
            bytes.insert(bytes.end(), src, src + TILE_BYTE_SIZE);
        }
    }
    return true;
}

bool LayerDocument::uploadTiles(VulkanContext& vk, uint32_t layerId, const std::vector<TileCoord>& coords, const uint8_t* packed) {
    SparseRasterLayer* layer = findLayer(layerId);
    if (!gpuReady_ || layer == nullptr || packed == nullptr || stagingMapped_ == nullptr) return false;
    size_t cursor = 0;
    while (cursor < coords.size()) {
        beginGpu(vk);
        VkCommandBufferBeginInfo begin = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        };
        if (vkBeginCommandBuffer(cmd_, &begin) != VK_SUCCESS) return false;
        size_t batch = 0;
        while (cursor < coords.size() && batch < kMaxSnapshots) {
            TileHandle handle = layer->getOrCreateTile(coords[cursor], pool_, cmd_);
            if (handle.valid()) {
                std::memcpy(stagingMapped_ + batch * TILE_BYTE_SIZE, packed + cursor * TILE_BYTE_SIZE, TILE_BYTE_SIZE);
                memBarrier(cmd_, VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                           VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
                VkBufferImageCopy region{};
                region.bufferOffset = batch * TILE_BYTE_SIZE;
                region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                region.imageExtent = {TILE_SIZE, TILE_SIZE, 1};
                vkCmdCopyBufferToImage(cmd_, stagingBuffer_, handle.image, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
                flattened_.erase(coords[cursor]);
                ++batch;
            }
            ++cursor;
        }
        memBarrier(cmd_, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        if (vkEndCommandBuffer(cmd_) != VK_SUCCESS || !submitAndWait(vk)) return false;
    }
    ++generation_;
    return true;
}

void LayerDocument::discardTiles(VulkanContext& vk, uint32_t layerId, const std::vector<TileCoord>& coords) {
    SparseRasterLayer* layer = findLayer(layerId);
    if (!gpuReady_ || layer == nullptr || coords.empty()) return;
    beginGpu(vk);
    for (TileCoord coord : coords) {
        layer->removeTile(coord, pool_);
        flattened_.erase(coord);
    }
    ++generation_;
}

bool LayerDocument::commitTileUndo(
    uint32_t layerId,
    const std::vector<TileCoord>& coords,
    const std::vector<uint8_t>& before,
    const std::vector<char>& existedBefore,
    const std::vector<uint8_t>& after
) {
    if (coords.empty()) return false;
    if (before.size() < coords.size() * TILE_BYTE_SIZE || after.size() < coords.size() * TILE_BYTE_SIZE) return false;
    if (existedBefore.size() < coords.size()) return false;
    StrokeUndoCommand cmd;
    cmd.targetLayerId = layerId;
    cmd.serial = nextSerial_++;
    cmd.ready = true;
    for (size_t i = 0; i < coords.size(); ++i) {
        const uint8_t* beforePx = before.data() + i * TILE_BYTE_SIZE;
        const uint8_t* afterPx = after.data() + i * TILE_BYTE_SIZE;
        const bool existed = existedBefore[i] != 0;
        const bool existsAfter = rgba16fTileHasPaint(afterPx, TILE_BYTE_SIZE);
        if (!existed && !existsAfter) continue;
        CompressedTileDelta delta;
        delta.coord = coords[i];
        delta.existedBefore = existed;
        delta.existsAfter = existsAfter;
        if (existed) delta.beforeLz4 = UndoRedoManager::compressTileRaw(beforePx);
        if (existsAfter) delta.afterLz4 = UndoRedoManager::compressTileRaw(afterPx);
        cmd.tileDeltas.push_back(std::move(delta));
    }
    if (cmd.tileDeltas.empty()) return false;
    undo_.pushCommand(std::move(cmd));
    StrokeUndoCommand stored;
    if (undo_.copyBack(false, stored)) journalCommand(stored, true);
    touchDocumentMeta();
    ++generation_;
    invalidateFlattened();
    return true;
}

bool LayerDocument::dispatchAdjustments(
    VulkanContext& vk,
    uint32_t layerId,
    const AdjustmentDispatch& params,
    const std::vector<TileCoord>& coords
) {
    SparseRasterLayer* layer = findLayer(layerId);
    if (!adjustReady_ || layer == nullptr) return false;
    for (TileCoord coord : coords) {
        auto it = layer->tiles.find(coord);
        if (it == layer->tiles.end()) continue;
        beginGpu(vk);
        VkCommandBufferBeginInfo begin = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        };
        if (vkBeginCommandBuffer(cmd_, &begin) != VK_SUCCESS) return false;
        uint32_t useSelection = 0;
        VkImageView selection = selectionViewFor(cmd_, coord, useSelection);
        transition(cmd_, scratch_, VK_IMAGE_LAYOUT_GENERAL, 0, VK_ACCESS_SHADER_WRITE_BIT,
                   VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        VkDescriptorSet set = allocateSet(adjustLayout_);
        if (set == VK_NULL_HANDLE || selection == VK_NULL_HANDLE) return false;
        VkDescriptorImageInfo srcInfo = {sampler_, it->second.view, VK_IMAGE_LAYOUT_GENERAL};
        VkDescriptorImageInfo dstInfo = {VK_NULL_HANDLE, scratch_.view, VK_IMAGE_LAYOUT_GENERAL};
        VkDescriptorImageInfo selInfo = {sampler_, selection, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet writes[3] = {};
        writes[0] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0,
                     .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &srcInfo};
        writes[1] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 1,
                     .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &dstInfo};
        writes[2] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 2,
                     .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &selInfo};
        vkUpdateDescriptorSets(vk.device, 3, writes, 0, nullptr);
        vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_COMPUTE, adjustPipe_);
        vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_COMPUTE, adjustPipeLayout_, 0, 1, &set, 0, nullptr);
        AdjustPush push{
            coord.tx * static_cast<int32_t>(TILE_SIZE),
            coord.ty * static_cast<int32_t>(TILE_SIZE),
            static_cast<int32_t>(canvasW_),
            static_cast<int32_t>(canvasH_),
            params.mode,
            useSelection,
            params.hueDeg,
            params.saturation,
            params.brightness,
            params.curveShadows,
            params.curveMids,
            params.curveHighlights,
            params.chromaPx,
            params.halftoneCell,
        };
        vkCmdPushConstants(cmd_, adjustPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        vkCmdDispatch(cmd_, 32, 32, 1);
        memBarrier(cmd_, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkImageCopy region{};
        region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.extent = {TILE_SIZE, TILE_SIZE, 1};
        vkCmdCopyImage(cmd_, scratch_.image, VK_IMAGE_LAYOUT_GENERAL, it->second.image, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
        memBarrier(cmd_, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        if (vkEndCommandBuffer(cmd_) != VK_SUCCESS || !submitAndWait(vk)) return false;
        flattened_.erase(coord);
    }
    ++generation_;
    return true;
}

bool LayerDocument::dispatchBlur(
    VulkanContext& vk,
    uint32_t layerId,
    const std::vector<TileCoord>& coords,
    const uint8_t* originals,
    int radius,
    float sigma
) {
    SparseRasterLayer* layer = findLayer(layerId);
    if (!blurReady_ || layer == nullptr || originals == nullptr || coords.empty()) return false;
    const int clamped = std::clamp(radius, 0, 32);
    std::vector<uint8_t> ping(coords.size() * TILE_BYTE_SIZE, 0);
    auto dispatchPass = [&](size_t index, int pass, const uint8_t* originalBytes, uint8_t* output) -> bool {
        TileCoord coord = coords[index];
        auto it = layer->tiles.find(coord);
        if (it == layer->tiles.end()) return false;
        beginGpu(vk);
        VkCommandBufferBeginInfo begin = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        };
        if (vkBeginCommandBuffer(cmd_, &begin) != VK_SUCCESS) return false;
        if (pass == 1 && originalBytes != nullptr) {
            std::memcpy(stagingMapped_, originalBytes, TILE_BYTE_SIZE);
            transition(cmd_, holdTile_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            VkBufferImageCopy upload{};
            upload.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            upload.imageExtent = {TILE_SIZE, TILE_SIZE, 1};
            vkCmdCopyBufferToImage(cmd_, stagingBuffer_, holdTile_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &upload);
            transition(cmd_, holdTile_, VK_IMAGE_LAYOUT_GENERAL,
                       VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                       VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        }
        uint32_t useSelection = 0;
        VkImageView selection = selectionViewFor(cmd_, coord, useSelection);
        transition(cmd_, scratch_, VK_IMAGE_LAYOUT_GENERAL, 0, VK_ACCESS_SHADER_WRITE_BIT,
                   VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        VkImageView views[9];
        int slot = 0;
        for (int ty = -1; ty <= 1; ++ty) {
            for (int tx = -1; tx <= 1; ++tx) {
                views[slot++] = neighborView(*layer, {coord.tx + tx, coord.ty + ty});
            }
        }
        VkDescriptorSet set = allocateSet(blurLayout_);
        if (set == VK_NULL_HANDLE || selection == VK_NULL_HANDLE) return false;
        VkDescriptorImageInfo infos[12];
        VkWriteDescriptorSet writes[12];
        for (int i = 0; i < 9; ++i) {
            infos[i] = {sampler_, views[i], VK_IMAGE_LAYOUT_GENERAL};
            writes[i] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = static_cast<uint32_t>(i),
                         .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &infos[i]};
        }
        infos[9] = {sampler_, selection, VK_IMAGE_LAYOUT_GENERAL};
        infos[10] = {sampler_, pass == 1 ? holdTile_.view : it->second.view, VK_IMAGE_LAYOUT_GENERAL};
        infos[11] = {VK_NULL_HANDLE, scratch_.view, VK_IMAGE_LAYOUT_GENERAL};
        writes[9] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 9,
                     .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &infos[9]};
        writes[10] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 10,
                      .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &infos[10]};
        writes[11] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 11,
                      .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &infos[11]};
        vkUpdateDescriptorSets(vk.device, 12, writes, 0, nullptr);
        vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_COMPUTE, blurPipe_);
        vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_COMPUTE, blurPipeLayout_, 0, 1, &set, 0, nullptr);
        BlurPush push{
            coord.tx * static_cast<int32_t>(TILE_SIZE),
            coord.ty * static_cast<int32_t>(TILE_SIZE),
            clamped,
            pass,
            std::max(sigma, 0.35f),
            useSelection,
            static_cast<int32_t>(canvasW_),
            static_cast<int32_t>(canvasH_),
        };
        vkCmdPushConstants(cmd_, blurPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        vkCmdDispatch(cmd_, 1, 256, 1);
        memBarrier(cmd_, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {TILE_SIZE, TILE_SIZE, 1};
        vkCmdCopyImageToBuffer(cmd_, scratch_.image, VK_IMAGE_LAYOUT_GENERAL, stagingBuffer_, 1, &region);
        if (vkEndCommandBuffer(cmd_) != VK_SUCCESS || !submitAndWait(vk)) return false;
        std::memcpy(output + index * TILE_BYTE_SIZE, stagingMapped_, TILE_BYTE_SIZE);
        return true;
    };
    for (size_t i = 0; i < coords.size(); ++i) {
        if (!dispatchPass(i, 0, nullptr, ping.data())) return false;
    }
    if (!uploadTiles(vk, layerId, coords, ping.data())) return false;
    std::vector<uint8_t> vertical(coords.size() * TILE_BYTE_SIZE, 0);
    for (size_t i = 0; i < coords.size(); ++i) {
        if (!dispatchPass(i, 1, originals + i * TILE_BYTE_SIZE, vertical.data())) return false;
    }
    return uploadTiles(vk, layerId, coords, vertical.data());
}

bool LayerDocument::dispatchLiquify(
    VulkanContext& vk,
    uint32_t layerId,
    const LiquifyDispatch& mesh,
    const std::vector<TileCoord>& coords
) {
    SparseRasterLayer* layer = findLayer(layerId);
    if (!liquifyReady_ || layer == nullptr || mesh.verts == nullptr || mesh.gridW < 2 || mesh.gridH < 2) return false;
    const size_t floats = static_cast<size_t>(mesh.gridW) * mesh.gridH * 4u;
    if (floats > kMeshFloats || meshMapped_ == nullptr) return false;
    std::memcpy(meshMapped_, mesh.verts, floats * sizeof(float));
    std::vector<TileCoord> done;
    std::vector<uint8_t> warped;
    done.reserve(coords.size());
    warped.reserve(coords.size() * TILE_BYTE_SIZE);
    for (size_t index = 0; index < coords.size(); ++index) {
        TileCoord coord = coords[index];
        auto it = layer->tiles.find(coord);
        if (it == layer->tiles.end()) continue;
        beginGpu(vk);
        VkCommandBufferBeginInfo begin = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        };
        if (vkBeginCommandBuffer(cmd_, &begin) != VK_SUCCESS) return false;
        uint32_t useSelection = 0;
        VkImageView selection = selectionViewFor(cmd_, coord, useSelection);
        transition(cmd_, scratch_, VK_IMAGE_LAYOUT_GENERAL, 0, VK_ACCESS_SHADER_WRITE_BIT,
                   VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        VkImageView views[9];
        int slot = 0;
        for (int ty = -1; ty <= 1; ++ty) {
            for (int tx = -1; tx <= 1; ++tx) {
                views[slot++] = neighborView(*layer, {coord.tx + tx, coord.ty + ty});
            }
        }
        VkDescriptorSet set = allocateSet(liquifyLayout_);
        if (set == VK_NULL_HANDLE || selection == VK_NULL_HANDLE) return false;
        VkDescriptorImageInfo infos[11];
        VkWriteDescriptorSet writes[12];
        for (int i = 0; i < 9; ++i) {
            infos[i] = {sampler_, views[i], VK_IMAGE_LAYOUT_GENERAL};
            writes[i] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = static_cast<uint32_t>(i),
                         .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &infos[i]};
        }
        infos[9] = {sampler_, selection, VK_IMAGE_LAYOUT_GENERAL};
        infos[10] = {VK_NULL_HANDLE, scratch_.view, VK_IMAGE_LAYOUT_GENERAL};
        writes[9] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 9,
                     .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &infos[9]};
        writes[10] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 10,
                      .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &infos[10]};
        VkDescriptorBufferInfo meshInfo = {meshBuffer_, 0, floats * sizeof(float)};
        writes[11] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 11,
                      .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &meshInfo};
        vkUpdateDescriptorSets(vk.device, 12, writes, 0, nullptr);
        vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_COMPUTE, liquifyPipe_);
        vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_COMPUTE, liquifyPipeLayout_, 0, 1, &set, 0, nullptr);
        LiquifyPush push{
            coord.tx * static_cast<int32_t>(TILE_SIZE),
            coord.ty * static_cast<int32_t>(TILE_SIZE),
            static_cast<int32_t>(canvasW_),
            static_cast<int32_t>(canvasH_),
            mesh.gridW,
            mesh.gridH,
            mesh.originX,
            mesh.originY,
            mesh.cell,
            useSelection,
        };
        vkCmdPushConstants(cmd_, liquifyPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        vkCmdDispatch(cmd_, 32, 32, 1);
        memBarrier(cmd_, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {TILE_SIZE, TILE_SIZE, 1};
        vkCmdCopyImageToBuffer(cmd_, scratch_.image, VK_IMAGE_LAYOUT_GENERAL, stagingBuffer_, 1, &region);
        if (vkEndCommandBuffer(cmd_) != VK_SUCCESS || !submitAndWait(vk)) return false;
        done.push_back(coord);
        warped.insert(warped.end(), stagingMapped_, stagingMapped_ + TILE_BYTE_SIZE);
    }
    if (done.empty()) return true;
    return uploadTiles(vk, layerId, done, warped.data());
}
