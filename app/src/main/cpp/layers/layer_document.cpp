#include "layers/layer_document.h"
#include "layers/flipbook_preview.h"
#include "layers/flipbook_sequence_guard.h"

#include "core/vulkan_context.h"
#include "diag/diag_android.h"
#include "interop/ahb_interop.h"

#include <android/asset_manager.h>
#include <android/log.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <unistd.h>
#include <utility>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "KravationLayers", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "KravationLayers", __VA_ARGS__)

namespace {

constexpr uint32_t kBindlessSamplers = 64;
constexpr uint32_t kBlobLayerCap = 48;

struct GpuLayerDescriptor {
    uint32_t textureIndex;
    uint32_t maskIndex;
    uint32_t blendMode;
    float opacity;
    uint32_t isClippingMask;
    uint32_t pad0;
    uint32_t pad1;
    uint32_t pad2;
};
static_assert(sizeof(GpuLayerDescriptor) == 32, "LayerDescriptor must match tile_composite.comp");

struct GpuCompositeBlob {
    uint32_t layerCount;
    uint32_t pad0;
    uint32_t pad1;
    uint32_t pad2;
    float background[4];
    GpuLayerDescriptor layers[kBlobLayerCap];
};
static_assert(offsetof(GpuCompositeBlob, background) == 16, "blob header padding");
static_assert(offsetof(GpuCompositeBlob, layers) == 32, "blob layer offset");
static_assert(sizeof(GpuCompositeBlob) == 32 + kBlobLayerCap * 32, "blob size");

struct CommitPush {
    int32_t originX;
    int32_t originY;
    int32_t canvasW;
    int32_t canvasH;
    uint32_t alphaLock;
    float opacity;
    uint32_t eraser;
};
static_assert(sizeof(CommitPush) == 28, "CommitPush must match stroke_commit.comp");

struct CompositePush {
    uint32_t blobIndex;
};

struct FallbackPush {
    uint32_t blendMode;
    float opacity;
    uint32_t isClippingMask;
    uint32_t hasMask;
};
static_assert(sizeof(FallbackPush) == 16, "FallbackPush must match tile_composite_fallback.comp");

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
    const int read = AAsset_read(asset, code.data(), static_cast<size_t>(bytes));
    AAsset_close(asset);
    if (read != bytes) return VK_NULL_HANDLE;
    VkShaderModuleCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = static_cast<size_t>(bytes),
        .pCode = code.data(),
    };
    VkShaderModule module = VK_NULL_HANDLE;
    if (vkCreateShaderModule(device, &info, nullptr, &module) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    return module;
}

VkPipeline makeComputePipeline(VkDevice device, VkShaderModule module, VkPipelineLayout layout) {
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

void imageBarrier(
    VkCommandBuffer cmd,
    VkImage image,
    VkImageLayout oldLayout,
    VkImageLayout newLayout,
    VkAccessFlags srcAccess,
    VkAccessFlags dstAccess,
    VkPipelineStageFlags srcStage,
    VkPipelineStageFlags dstStage,
    uint32_t srcQueue,
    uint32_t dstQueue
) {
    VkImageMemoryBarrier barrier = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = srcAccess,
        .dstAccessMask = dstAccess,
        .oldLayout = oldLayout,
        .newLayout = newLayout,
        .srcQueueFamilyIndex = srcQueue,
        .dstQueueFamilyIndex = dstQueue,
        .image = image,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
    };
    vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &barrier);
}

void memoryBarrier(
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

} // namespace

LayerDocument::LayerDocument() : undo_(32ull << 20) {
    budgets_ = budgetsFromAvailMem(0);
    layers_.emplace_back(nextLayerId_++);
    layers_.back().name = "Layer 1";
    selected_ = 0;
}

LayerDocument::~LayerDocument() {
    shutdown();
}

void LayerDocument::setAvailMem(uint64_t availMem) {
    budgets_ = budgetsFromAvailMem(availMem);
    undo_.setBudget(budgets_.undoBytes);
    if (gpuReady_) {
        pool_.setMaxSlabs(budgets_.maxSlabs);
    }
    LOGI("RAM budgets tiles=%uMB undo=%uMB slabs=%u",
         static_cast<unsigned>(budgets_.tilePoolBytes >> 20),
         static_cast<unsigned>(budgets_.undoBytes >> 20),
         budgets_.maxSlabs);
}

bool LayerDocument::initialize(VulkanContext& vk, AAssetManager* assets) {
    if (gpuReady_) {
        return true;
    }
    vk_ = &vk;
    if (vk.device == VK_NULL_HANDLE) {
        return false;
    }
    if (!pool_.init(vk, budgets_.maxSlabs) || !pool_.storageSupported()) {
        LOGE("Tile pool init failed");
        shutdown();
        return false;
    }
    if (!createPipelines(assets)) {
        shutdown();
        return false;
    }
    if (layers_.empty()) {
        layers_.emplace_back(nextLayerId_++);
        selected_ = 0;
    }
    stopping_ = false;
    worker_ = std::thread([this] { workerMain(); });
    gpuReady_ = true;
    LOGI("Layer document ready (%s composite)", useBindless_ ? "bindless" : "fallback");
    return true;
}

void LayerDocument::shutdown() {
    {
        std::lock_guard<std::mutex> lock(queueMu_);
        stopping_ = true;
    }
    queueCv_.notify_all();
    inflightCv_.notify_all();
    undo_.stopWaiting();
    if (vk_ != nullptr && vk_->device != VK_NULL_HANDLE && (submitted_ || readbackActive_)) {
        vk_->queueSync.waitDeviceIdle(vk_->device);
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    store_.close();
    jobs_.clear();
    prunes_.clear();
    if (vk_ == nullptr || vk_->device == VK_NULL_HANDLE) {
        gpuReady_ = false;
        submitted_ = false;
        readbackActive_ = false;
        return;
    }
    VkDevice device = vk_->device;
    vk_->queueSync.waitDeviceIdle(device);
    for (SparseRasterLayer& layer : layers_) {
        layer.tiles.clear();
    }
    previewTiles_.clear();
    sessionActive_ = false;
    sessionLayerId_ = kNoLayerId;
    pool_.destroyAll();
    flattened_.clear();

    auto destroyPipeline = [device](VkPipeline& pipeline, VkPipelineLayout& layout, VkDescriptorSetLayout& setLayout) {
        if (pipeline != VK_NULL_HANDLE) vkDestroyPipeline(device, pipeline, nullptr);
        if (layout != VK_NULL_HANDLE) vkDestroyPipelineLayout(device, layout, nullptr);
        if (setLayout != VK_NULL_HANDLE) vkDestroyDescriptorSetLayout(device, setLayout, nullptr);
        pipeline = VK_NULL_HANDLE;
        layout = VK_NULL_HANDLE;
        setLayout = VK_NULL_HANDLE;
    };
    destroyPipeline(commitPipe_, commitPipeLayout_, commitLayout_);
    destroyPipeline(bindlessPipe_, bindlessPipeLayout_, bindlessLayout_);
    destroyPipeline(fallbackPipe_, fallbackPipeLayout_, fallbackLayout_);
    destroyPipeline(adjustPipe_, adjustPipeLayout_, adjustLayout_);
    destroyPipeline(blurPipe_, blurPipeLayout_, blurLayout_);
    destroyPipeline(liquifyPipe_, liquifyPipeLayout_, liquifyLayout_);
    if (descPool_ != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(device, descPool_, nullptr);
        descPool_ = VK_NULL_HANDLE;
    }
    if (sampler_ != VK_NULL_HANDLE) {
        vkDestroySampler(device, sampler_, nullptr);
        sampler_ = VK_NULL_HANDLE;
    }
    if (linearSampler_ != VK_NULL_HANDLE) {
        vkDestroySampler(device, linearSampler_, nullptr);
        linearSampler_ = VK_NULL_HANDLE;
    }
    if (blobMapped_ != nullptr) {
        vkUnmapMemory(device, blobMemory_);
        blobMapped_ = nullptr;
    }
    if (blobBuffer_ != VK_NULL_HANDLE) vkDestroyBuffer(device, blobBuffer_, nullptr);
    if (blobMemory_ != VK_NULL_HANDLE) vkFreeMemory(device, blobMemory_, nullptr);
    blobBuffer_ = VK_NULL_HANDLE;
    blobMemory_ = VK_NULL_HANDLE;
    if (stagingMapped_ != nullptr) {
        vkUnmapMemory(device, stagingMemory_);
        stagingMapped_ = nullptr;
    }
    if (stagingBuffer_ != VK_NULL_HANDLE) vkDestroyBuffer(device, stagingBuffer_, nullptr);
    if (stagingMemory_ != VK_NULL_HANDLE) vkFreeMemory(device, stagingMemory_, nullptr);
    stagingBuffer_ = VK_NULL_HANDLE;
    stagingMemory_ = VK_NULL_HANDLE;
    destroyImage(scratch_);
    destroyImage(clip_);
    destroyImage(curvesLut_);
    destroyImage(sessionSrc_);
    destroyImage(sessionTemp_);
    destroyImage(dispGrid_);
    if (cmd_ != VK_NULL_HANDLE && vk_->commandPool != VK_NULL_HANDLE) {
        vkFreeCommandBuffers(device, vk_->commandPool, 1, &cmd_);
        cmd_ = VK_NULL_HANDLE;
    }
    if (fence_ != VK_NULL_HANDLE) {
        vkDestroyFence(device, fence_, nullptr);
        fence_ = VK_NULL_HANDLE;
    }
    if (doneSem_ != VK_NULL_HANDLE) {
        vkDestroySemaphore(device, doneSem_, nullptr);
        doneSem_ = VK_NULL_HANDLE;
    }
    gpuReady_ = false;
    submitted_ = false;
    readbackActive_ = false;
    copyDone_ = true;
    undo_.clear();
}

bool LayerDocument::createImage2D(
    GpuImage& image,
    uint32_t width,
    uint32_t height,
    VkFormat format,
    VkImageUsageFlags usage
) {
    destroyImage(image);
    VkImageCreateInfo imageInfo = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = format,
        .extent = {std::max(1u, width), std::max(1u, height), 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (vkCreateImage(vk_->device, &imageInfo, nullptr, &image.image) != VK_SUCCESS) {
        return false;
    }
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(vk_->device, image.image, &req);
    VkMemoryAllocateInfo alloc = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = req.size,
        .memoryTypeIndex = vk_->findMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
    };
    if (vkAllocateMemory(vk_->device, &alloc, nullptr, &image.memory) != VK_SUCCESS ||
        vkBindImageMemory(vk_->device, image.image, image.memory, 0) != VK_SUCCESS) {
        destroyImage(image);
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
    image.width = std::max(1u, width);
    image.height = std::max(1u, height);
    if (vkCreateImageView(vk_->device, &view, nullptr, &image.view) != VK_SUCCESS) {
        destroyImage(image);
        return false;
    }
    return true;
}

bool LayerDocument::createScratch(GpuImage& image, VkImageUsageFlags usage) {
    return createImage2D(image, TILE_SIZE, TILE_SIZE, VK_FORMAT_R16G16B16A16_SFLOAT, usage);
}

void LayerDocument::destroyImage(GpuImage& image) {
    if (vk_ == nullptr || vk_->device == VK_NULL_HANDLE) {
        image = {};
        return;
    }
    if (image.view != VK_NULL_HANDLE) vkDestroyImageView(vk_->device, image.view, nullptr);
    if (image.image != VK_NULL_HANDLE) vkDestroyImage(vk_->device, image.image, nullptr);
    if (image.memory != VK_NULL_HANDLE) vkFreeMemory(vk_->device, image.memory, nullptr);
    image = {};
}

bool LayerDocument::createPipelines(AAssetManager* assets) {
    VkDevice device = vk_->device;
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(vk_->physicalDevice, &props);
    const bool samplerLimitOk = props.limits.maxPerStageDescriptorSamplers >= kBindlessSamplers;
    useBindless_ = vk_->bindlessCompositeReady && samplerLimitOk;

    VkSamplerCreateInfo samplerInfo = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_NEAREST,
        .minFilter = VK_FILTER_NEAREST,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    };
    if (vkCreateSampler(device, &samplerInfo, nullptr, &sampler_) != VK_SUCCESS) {
        return false;
    }

    VkSamplerCreateInfo linearSamplerInfo = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR,
        .minFilter = VK_FILTER_LINEAR,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    };
    if (vkCreateSampler(device, &linearSamplerInfo, nullptr, &linearSampler_) != VK_SUCCESS) {
        return false;
    }

    // Fallback compositing allocates one set per layer per tile, and each set
    // holds two storage images. 24 layers * 96 tiles * 2 = 4608, plus the
    // stroke-commit sets recorded in the same submit.
    VkDescriptorPoolSize poolSizes[] = {
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8192},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 8192},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 512},
    };
    VkDescriptorPoolCreateInfo poolInfo = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 8192,
        .poolSizeCount = 3,
        .pPoolSizes = poolSizes,
    };
    if (vkCreateDescriptorPool(device, &poolInfo, nullptr, &descPool_) != VK_SUCCESS) {
        return false;
    }

    VkCommandBufferAllocateInfo cmdInfo = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = vk_->commandPool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1,
    };
    if (vkAllocateCommandBuffers(device, &cmdInfo, &cmd_) != VK_SUCCESS) {
        return false;
    }
    VkFenceCreateInfo fenceInfo = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (vkCreateFence(device, &fenceInfo, nullptr, &fence_) != VK_SUCCESS) {
        return false;
    }
    VkExportSemaphoreCreateInfo exportInfo = {
        .sType = VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT,
    };
    VkSemaphoreCreateInfo semInfo = {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
        .pNext = &exportInfo,
    };
    if (vkCreateSemaphore(device, &semInfo, nullptr, &doneSem_) != VK_SUCCESS) {
        semInfo.pNext = nullptr;
        if (vkCreateSemaphore(device, &semInfo, nullptr, &doneSem_) != VK_SUCCESS) {
            return false;
        }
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
    void* stagingVoid = nullptr;
    if (!hostBuffer(
            static_cast<VkDeviceSize>(kMaxSnapshots) * TILE_BYTE_SIZE,
            VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            stagingBuffer_,
            stagingMemory_,
            stagingVoid)) {
        return false;
    }
    stagingMapped_ = static_cast<uint8_t*>(stagingVoid);
    void* blobVoid = nullptr;
    if (!hostBuffer(
            static_cast<VkDeviceSize>(kMaxBlobs) * sizeof(GpuCompositeBlob),
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
            blobBuffer_,
            blobMemory_,
            blobVoid)) {
        return false;
    }
    blobMapped_ = blobVoid;

    const VkImageUsageFlags scratchUsage =
        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!createScratch(scratch_, scratchUsage) || !createScratch(clip_, scratchUsage)) {
        return false;
    }

    VkDescriptorSetLayoutBinding commitBindings[2] = {
        {0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    };
    VkDescriptorSetLayoutCreateInfo commitSetInfo = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 2,
        .pBindings = commitBindings,
    };
    if (vkCreateDescriptorSetLayout(device, &commitSetInfo, nullptr, &commitLayout_) != VK_SUCCESS) {
        return false;
    }
    VkPushConstantRange commitPush = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(CommitPush)};
    VkPipelineLayoutCreateInfo commitLayoutInfo = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1,
        .pSetLayouts = &commitLayout_,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &commitPush,
    };
    if (vkCreatePipelineLayout(device, &commitLayoutInfo, nullptr, &commitPipeLayout_) != VK_SUCCESS) {
        return false;
    }
    VkShaderModule commitMod = loadSpv(device, assets, "shaders/stroke_commit.comp.spv");
    commitPipe_ = makeComputePipeline(device, commitMod, commitPipeLayout_);
    if (commitMod != VK_NULL_HANDLE) vkDestroyShaderModule(device, commitMod, nullptr);
    if (commitPipe_ == VK_NULL_HANDLE) return false;

    VkDescriptorSetLayoutBinding fallbackBindings[4] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {3, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    };
    VkDescriptorSetLayoutCreateInfo fallbackSetInfo = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 4,
        .pBindings = fallbackBindings,
    };
    if (vkCreateDescriptorSetLayout(device, &fallbackSetInfo, nullptr, &fallbackLayout_) != VK_SUCCESS) {
        return false;
    }
    VkPushConstantRange fallbackPush = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(FallbackPush)};
    VkPipelineLayoutCreateInfo fallbackLayoutInfo = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1,
        .pSetLayouts = &fallbackLayout_,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &fallbackPush,
    };
    if (vkCreatePipelineLayout(device, &fallbackLayoutInfo, nullptr, &fallbackPipeLayout_) != VK_SUCCESS) {
        return false;
    }
    VkShaderModule fallbackMod = loadSpv(device, assets, "shaders/tile_composite_fallback.comp.spv");
    fallbackPipe_ = makeComputePipeline(device, fallbackMod, fallbackPipeLayout_);
    if (fallbackMod != VK_NULL_HANDLE) vkDestroyShaderModule(device, fallbackMod, nullptr);
    if (fallbackPipe_ == VK_NULL_HANDLE) return false;

    if (useBindless_) {
        VkDescriptorSetLayoutBinding bindlessBindings[3] = {
            {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kBindlessSamplers, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        };
        VkDescriptorBindingFlags flags[3] = {
            VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT,
            0,
            0,
        };
        VkDescriptorSetLayoutBindingFlagsCreateInfo flagsInfo = {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
            .bindingCount = 3,
            .pBindingFlags = flags,
        };
        VkDescriptorSetLayoutCreateInfo bindlessSetInfo = {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .pNext = &flagsInfo,
            .bindingCount = 3,
            .pBindings = bindlessBindings,
        };
        if (vkCreateDescriptorSetLayout(device, &bindlessSetInfo, nullptr, &bindlessLayout_) != VK_SUCCESS) {
            useBindless_ = false;
        } else {
            VkPushConstantRange bindlessPush = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(CompositePush)};
            VkPipelineLayoutCreateInfo bindlessLayoutInfo = {
                .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                .setLayoutCount = 1,
                .pSetLayouts = &bindlessLayout_,
                .pushConstantRangeCount = 1,
                .pPushConstantRanges = &bindlessPush,
            };
            VkShaderModule bindlessMod = loadSpv(device, assets, "shaders/tile_composite.comp.spv");
            if (vkCreatePipelineLayout(device, &bindlessLayoutInfo, nullptr, &bindlessPipeLayout_) != VK_SUCCESS) {
                useBindless_ = false;
            } else {
                bindlessPipe_ = makeComputePipeline(device, bindlessMod, bindlessPipeLayout_);
                if (bindlessPipe_ == VK_NULL_HANDLE) useBindless_ = false;
            }
            if (bindlessMod != VK_NULL_HANDLE) vkDestroyShaderModule(device, bindlessMod, nullptr);
        }
    }
    if (!useBindless_) {
        LOGI("Using fallback layer compositor");
    }

    // Phase 5: 256x1 RGBA16F Curves LUT + Adjustments, Gaussian Blur, and Liquify compute pipelines.
    if (!createImage2D(
            curvesLut_,
            256u,
            1u,
            VK_FORMAT_R16G16B16A16_SFLOAT,
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
        LOGE("Failed to create curves LUT image");
    }

    {
        VkDescriptorSetLayoutBinding bindings[3] = {
            {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        };
        VkDescriptorSetLayoutCreateInfo setInfo = {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount = 3,
            .pBindings = bindings,
        };
        if (vkCreateDescriptorSetLayout(device, &setInfo, nullptr, &adjustLayout_) == VK_SUCCESS) {
            VkPushConstantRange pushRange = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 56u};
            VkPipelineLayoutCreateInfo plInfo = {
                .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                .setLayoutCount = 1,
                .pSetLayouts = &adjustLayout_,
                .pushConstantRangeCount = 1,
                .pPushConstantRanges = &pushRange,
            };
            if (vkCreatePipelineLayout(device, &plInfo, nullptr, &adjustPipeLayout_) == VK_SUCCESS) {
                VkShaderModule mod = loadSpv(device, assets, "shaders/layer_adjustments.comp.spv");
                adjustPipe_ = makeComputePipeline(device, mod, adjustPipeLayout_);
                if (mod != VK_NULL_HANDLE) vkDestroyShaderModule(device, mod, nullptr);
            }
        }
    }

    {
        VkDescriptorSetLayoutBinding bindings[2] = {
            {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        };
        VkDescriptorSetLayoutCreateInfo setInfo = {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount = 2,
            .pBindings = bindings,
        };
        if (vkCreateDescriptorSetLayout(device, &setInfo, nullptr, &blurLayout_) == VK_SUCCESS) {
            VkPushConstantRange pushRange = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 32u};
            VkPipelineLayoutCreateInfo plInfo = {
                .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                .setLayoutCount = 1,
                .pSetLayouts = &blurLayout_,
                .pushConstantRangeCount = 1,
                .pPushConstantRanges = &pushRange,
            };
            if (vkCreatePipelineLayout(device, &plInfo, nullptr, &blurPipeLayout_) == VK_SUCCESS) {
                VkShaderModule mod = loadSpv(device, assets, "shaders/tile_gaussian_blur.comp.spv");
                blurPipe_ = makeComputePipeline(device, mod, blurPipeLayout_);
                if (mod != VK_NULL_HANDLE) vkDestroyShaderModule(device, mod, nullptr);
            }
        }
    }

    {
        VkDescriptorSetLayoutBinding bindings[3] = {
            {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        };
        VkDescriptorSetLayoutCreateInfo setInfo = {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount = 3,
            .pBindings = bindings,
        };
        if (vkCreateDescriptorSetLayout(device, &setInfo, nullptr, &liquifyLayout_) == VK_SUCCESS) {
            VkPushConstantRange pushRange = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 24u};
            VkPipelineLayoutCreateInfo plInfo = {
                .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                .setLayoutCount = 1,
                .pSetLayouts = &liquifyLayout_,
                .pushConstantRangeCount = 1,
                .pPushConstantRanges = &pushRange,
            };
            if (vkCreatePipelineLayout(device, &plInfo, nullptr, &liquifyPipeLayout_) == VK_SUCCESS) {
                VkShaderModule mod = loadSpv(device, assets, "shaders/tile_liquify.comp.spv");
                liquifyPipe_ = makeComputePipeline(device, mod, liquifyPipeLayout_);
                if (mod != VK_NULL_HANDLE) vkDestroyShaderModule(device, mod, nullptr);
            }
        }
    }

    return true;
}

VkDescriptorSet LayerDocument::allocateSet(VkDescriptorSetLayout layout) {
    if (layout == VK_NULL_HANDLE || descPool_ == VK_NULL_HANDLE) {
        return VK_NULL_HANDLE;
    }
    VkDescriptorSetAllocateInfo info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = descPool_,
        .descriptorSetCount = 1,
        .pSetLayouts = &layout,
    };
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (vkAllocateDescriptorSets(vk_->device, &info, &set) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    return set;
}

void LayerDocument::transition(
    VkCommandBuffer cmd,
    GpuImage& image,
    VkImageLayout next,
    VkAccessFlags srcAccess,
    VkAccessFlags dstAccess,
    VkPipelineStageFlags srcStage,
    VkPipelineStageFlags dstStage
) {
    if (image.image == VK_NULL_HANDLE || image.layout == next) {
        return;
    }
    imageBarrier(cmd, image.image, image.layout, next, srcAccess, dstAccess, srcStage, dstStage,
                 VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED);
    image.layout = next;
}

void LayerDocument::noteGpuFailure(VkResult result) {
    if (result == VK_SUCCESS) return;
    const bool first = gpuHealth_.healthy();
    gpuHealth_.observe(result);
    if (first) KLOG_E("KravationLayers", "GPU completion failed (%d); refusing further work and saves", static_cast<int>(result));
    undo_.stopWaiting();
}

bool LayerDocument::beginGpu(VulkanContext& vk) {
    if (gpuFaulted()) return false;
    if (vk_ != &vk) { noteGpuFailure(VK_ERROR_INITIALIZATION_FAILED); return false; }
    drainPrunes();
    if (submitted_) {
        if (readbackActive_) {
            std::unique_lock<std::mutex> lock(inflightMu_);
            inflightCv_.wait(lock, [&] { return copyDone_ || stopping_; });
            if (!copyDone_ || gpuFaulted()) return false;
            readbackActive_ = false;
        } else if (fence_ != VK_NULL_HANDLE) {
            const VkResult result = vkWaitForFences(vk.device, 1, &fence_, VK_TRUE, UINT64_MAX);
            if (result != VK_SUCCESS) { noteGpuFailure(result); return false; }
        }
        if (gpuFaulted()) return false;
        drainPrunes();
        if (fence_ != VK_NULL_HANDLE) {
            const VkResult result = vkResetFences(vk.device, 1, &fence_);
            if (result != VK_SUCCESS) { noteGpuFailure(result); return false; }
        }
        submitted_ = false;
    }
    if (cmd_ != VK_NULL_HANDLE) {
        const VkResult result = vkResetCommandBuffer(cmd_, 0);
        if (result != VK_SUCCESS) { noteGpuFailure(result); return false; }
    }
    if (descPool_ != VK_NULL_HANDLE) {
        const VkResult result = vkResetDescriptorPool(vk.device, descPool_, 0);
        if (result != VK_SUCCESS) { noteGpuFailure(result); return false; }
    }
    return !gpuFaulted();
}

void LayerDocument::drainPrunes() {
    std::vector<PruneRequest> local;
    {
        std::lock_guard<std::mutex> lock(inflightMu_);
        local.swap(prunes_);
    }
    for (const PruneRequest& req : local) {
        SparseRasterLayer* layer = findLayer(req.layerId);
        if (layer == nullptr) continue;
        auto it = layer->tiles.find(req.coord);
        if (it == layer->tiles.end()) continue;
        if (pool_.freeIfSerial(it->second, req.serial)) {
            layer->tiles.erase(it);
        }
    }
}

void LayerDocument::waitForWorkerIdle() {
    std::unique_lock<std::mutex> lock(queueMu_);
    idleCv_.wait(lock, [&] { return jobs_.empty() && !workerBusy_; });
}

void LayerDocument::workerMain() {
    while (true) {
        ReadbackJob job;
        {
            std::unique_lock<std::mutex> lock(queueMu_);
            queueCv_.wait(lock, [&] { return stopping_ || !jobs_.empty(); });
            if (jobs_.empty()) {
                workerBusy_ = false;
                idleCv_.notify_all();
                return;
            }
            job = std::move(jobs_.front());
            jobs_.erase(jobs_.begin());
            workerBusy_ = true;
        }
        VkResult waitResult = VK_ERROR_INITIALIZATION_FAILED;
        if (job.fence != VK_NULL_HANDLE && vk_ != nullptr && vk_->device != VK_NULL_HANDLE)
            waitResult = vkWaitForFences(vk_->device, 1, &job.fence, VK_TRUE, UINT64_MAX);
        std::vector<CompressedTileDelta> deltas;
        std::vector<PruneRequest> localPrunes;
        const bool consumed = consumeCompletedReadback(gpuHealth_, waitResult, job.mapped != nullptr, [&] {
            for (const Snap& snap : job.snaps) {
                const bool hasAfter = snap.afterOff != static_cast<size_t>(-1);
                const uint8_t* after = hasAfter ? job.mapped + snap.afterOff : nullptr;
                const bool existsAfter = after != nullptr && rgba16fTileHasPaint(after, TILE_BYTE_SIZE);
                if (!existsAfter) {
                    localPrunes.push_back(PruneRequest{job.layerId, snap.coord, job.serial});
                }
                if (!snap.existedBefore && !existsAfter) {
                    continue;
                }
                CompressedTileDelta delta;
                delta.coord = snap.coord;
                delta.existedBefore = snap.existedBefore;
                delta.existsAfter = existsAfter;
                if (snap.existedBefore && snap.beforeOff != static_cast<size_t>(-1)) {
                    const uint8_t* before = job.mapped + snap.beforeOff;
                    delta.beforeRaw.assign(before, before + TILE_BYTE_SIZE);
                }
                if (existsAfter) {
                    delta.afterRaw.assign(after, after + TILE_BYTE_SIZE);
                }
                deltas.push_back(std::move(delta));
            }
        }, [&](VkResult failure) { noteGpuFailure(failure); });
        if (!consumed) {
            // Never inspect mapped pixels, prune tiles, or publish undo/journal
            // after an unconfirmed GPU completion. Wake both renderer and save.
            { std::lock_guard<std::mutex> lock(inflightMu_); copyDone_ = true; }
            inflightCv_.notify_all();
            { std::lock_guard<std::mutex> lock(queueMu_); workerBusy_ = false; idleCv_.notify_all(); }
            continue;
        }
        {
            std::lock_guard<std::mutex> lock(inflightMu_);
            prunes_.insert(prunes_.end(), localPrunes.begin(), localPrunes.end());
            copyDone_ = true;
        }
        inflightCv_.notify_all();
        undo_.appendReadback(job.serial, std::move(deltas), false);
        undo_.compressCommand(job.serial);
        if (job.markReady) {
            StrokeUndoCommand compressed;
            if (undo_.copyBySerial(job.serial, compressed)) {
                journalCommand(compressed, true);
            }
            undo_.markReady(job.serial);
        }
        {
            std::lock_guard<std::mutex> lock(queueMu_);
            workerBusy_ = false;
            if (jobs_.empty() || stopping_) {
                idleCv_.notify_all();
            }
        }
        if (stopping_) {
            return;
        }
    }
}

void LayerDocument::enqueueReadback(ReadbackJob job) {
    {
        std::lock_guard<std::mutex> lock(inflightMu_);
        copyDone_ = false;
        readbackActive_ = true;
    }
    {
        std::lock_guard<std::mutex> lock(queueMu_);
        jobs_.push_back(std::move(job));
    }
    queueCv_.notify_one();
}

int LayerDocument::submit(VulkanContext& vk, VkCommandBuffer cmd, int eglFenceFd, bool hasReadback, ReadbackJob job) {
    bool hasWait = vk.importEglFenceIntoSemaphore(eglFenceFd);
    // ALL_COMMANDS matches the stroke compositor: the imported GLES fence must
    // cover the canvas ownership acquire even when its source stage is TOP_OF_PIPE.
    VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo submitInfo = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .waitSemaphoreCount = hasWait ? 1u : 0u,
        .pWaitSemaphores = hasWait ? &vk.strokeReadySemaphore : nullptr,
        .pWaitDstStageMask = hasWait ? &waitStage : nullptr,
        .commandBufferCount = 1,
        .pCommandBuffers = &cmd,
        .signalSemaphoreCount = doneSem_ != VK_NULL_HANDLE ? 1u : 0u,
        .pSignalSemaphores = doneSem_ != VK_NULL_HANDLE ? &doneSem_ : nullptr,
    };
    const VkResult submitResult = vk.queueSync.submit(vk.graphicsComputeQueue, 1, &submitInfo, fence_);
    if (submitResult != VK_SUCCESS) {
        noteGpuFailure(submitResult);
        return -1;
    }
    submitted_ = true;
    if (hasReadback) {
        job.fence = fence_;
        job.mapped = stagingMapped_;
        enqueueReadback(std::move(job));
    }
    int fd = vk.exportSemaphoreSyncFd(doneSem_);
    if (fd < 0) {
        const VkResult result = vkWaitForFences(vk.device, 1, &fence_, VK_TRUE, UINT64_MAX);
        if (result != VK_SUCCESS) noteGpuFailure(result);
    }
    return fd;
}

SparseRasterLayer* LayerDocument::selectedLayer() {
    if (selected_ >= layers_.size()) return nullptr;
    return &layers_[selected_];
}

SparseRasterLayer* LayerDocument::findLayer(uint32_t id) {
    for (SparseRasterLayer& layer : layers_) {
        if (layer.layerId == id) return &layer;
    }
    return nullptr;
}

const SparseRasterLayer* LayerDocument::findLayer(uint32_t id) const {
    for (const SparseRasterLayer& layer : layers_) {
        if (layer.layerId == id) return &layer;
    }
    return nullptr;
}

int LayerDocument::layerStorageIndex(uint32_t id) const {
    for (int i = 0; i < static_cast<int>(layers_.size()); ++i) {
        if (layers_[static_cast<size_t>(i)].layerId == id) return i;
    }
    return -1;
}

void LayerDocument::freeLayerTiles(SparseRasterLayer& layer) {
    for (auto& entry : layer.tiles) {
        pool_.freeTile(entry.second);
    }
    layer.tiles.clear();
}

void LayerDocument::onCanvasResized(uint32_t width, uint32_t height) {
    if (!gpuReady_ || boundW_ != 0) return;
    if (width == canvasW_ && height == canvasH_) return;
    canvasW_ = width;
    canvasH_ = height;
    invalidateFlattened();
}

void LayerDocument::invalidateFlattened() {
    flattened_.clear();
    ++generation_;
}

void LayerDocument::forgetPixels() {
    if (gpuFaulted()) return;
    if (!gpuReady_ || vk_ == nullptr) {
        for (SparseRasterLayer& layer : layers_) layer.tiles.clear();
        undo_.clear();
        flattened_.clear();
        if (store_.isOpen()) {
            store_.clearTiles();
            touchDocumentMeta();
        }
        ++generation_;
        return;
    }
    if (!beginGpu(*vk_)) return;
    for (SparseRasterLayer& layer : layers_) {
        freeLayerTiles(layer);
    }
    undo_.clear();
    flattened_.clear();
    if (store_.isOpen()) {
        store_.clearTiles();
        touchDocumentMeta();
    }
    ++generation_;
}

bool LayerDocument::recordComposite(
    VkCommandBuffer cmd,
    SharedStrokeSurface& canvas,
    int32_t visMinTx,
    int32_t visMinTy,
    int32_t visMaxTx,
    int32_t visMaxTy
) {
    if (canvas.vkImage == VK_NULL_HANDLE || canvasW_ == 0 || canvasH_ == 0) {
        return false;
    }
    TileRange visible;
    visible.minTx = visMinTx;
    visible.minTy = visMinTy;
    visible.maxTx = visMaxTx;
    visible.maxTy = visMaxTy;
    if (visible.empty()) {
        return false;
    }
    std::vector<TileCoord> todo;
    for (int32_t ty = visible.minTy; ty <= visible.maxTy; ++ty) {
        for (int32_t tx = visible.minTx; tx <= visible.maxTx; ++tx) {
            TileCoord coord{tx, ty};
            if (flattened_.find(coord) != flattened_.end()) continue;
            todo.push_back(coord);
            if (todo.size() >= kMaxBlobs) break;
        }
        if (todo.size() >= kMaxBlobs) break;
    }
    if (todo.empty()) {
        return false;
    }

    const uint32_t foreign = vk_->hasForeignQueueFamily ? VK_QUEUE_FAMILY_FOREIGN_EXT : VK_QUEUE_FAMILY_IGNORED;
    const uint32_t local = vk_->hasForeignQueueFamily ? vk_->graphicsComputeQueueFamily : VK_QUEUE_FAMILY_IGNORED;
    imageBarrier(
        cmd, canvas.vkImage,
        VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        0, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        foreign, local
    );

    auto reuseSrc = [](VkImageLayout layout, VkAccessFlags& access, VkPipelineStageFlags& stage) {
        if (layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL || layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) {
            access = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
            stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        } else if (layout == VK_IMAGE_LAYOUT_GENERAL) {
            access = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
            stage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        } else {
            access = 0;
            stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        }
    };

    // The previous frame is composed beneath the selected frame. This is a
    // transient preview and never changes persisted layer properties.
    const int onionIndex = flipbookOnionPreviousIndex(layerStorageIndex(flipbookLayer_),
                                                       flipbookLayer_ != 0 && flipbookOnion_);
    const uint32_t onionId = onionIndex >= 0 ? layers_[static_cast<size_t>(onionIndex)].layerId : 0;
    auto* blobs = static_cast<GpuCompositeBlob*>(blobMapped_);
    uint32_t blobIndex = 0;
    for (TileCoord coord : todo) {
        std::vector<StackLayerInfo> infos;
        infos.reserve(layers_.size());
        for (const SparseRasterLayer& layer : layers_) {
            StackLayerInfo info;
            info.visible = flipbookLayerVisible(flipbookLayer_, layer.layerId, layer.visible, onionId);
            info.clippingMask = flipbookLayer_ == 0 && layer.clippingMask;
            info.opacity = flipbookLayerOpacity(flipbookLayer_, layer.layerId, layer.opacity, onionId);
            info.hasTile = resolveLayerTile(layer, coord) != nullptr;
            info.hasMask = flipbookLayer_ == 0 && layer.maskLayerId != kNoLayerId;
            if (info.hasMask) {
                const SparseRasterLayer* mask = findLayer(layer.maskLayerId);
                info.maskHasTile = mask != nullptr && mask->tiles.find(coord) != mask->tiles.end();
            }
            infos.push_back(info);
        }
        const std::vector<int> selected = selectLayersForTile(infos);

        if (useBindless_ && bindlessPipe_ != VK_NULL_HANDLE && blobIndex < kMaxBlobs) {
            GpuCompositeBlob& blob = blobs[blobIndex];
            std::memset(&blob, 0, sizeof(blob));
            blob.background[0] = bgR_;
            blob.background[1] = bgG_;
            blob.background[2] = bgB_;
            blob.background[3] = bgA_;
            std::vector<VkImageView> views;
            views.reserve(selected.size() * 2u + 1u);
            for (int index : selected) {
                if (blob.layerCount >= kBlobLayerCap || views.size() + 2 > kBindlessSamplers) break;
                const SparseRasterLayer& layer = layers_[static_cast<size_t>(index)];
                const TileHandle* tilePtr = resolveLayerTile(layer, coord);
                if (tilePtr == nullptr) continue;
                GpuLayerDescriptor desc{};
                desc.textureIndex = static_cast<uint32_t>(views.size());
                views.push_back(tilePtr->view);
                desc.maskIndex = kNoLayerId;
                if (flipbookLayer_ == 0 && layer.maskLayerId != kNoLayerId) {
                    const SparseRasterLayer* mask = findLayer(layer.maskLayerId);
                    if (mask != nullptr) {
                        auto maskIt = mask->tiles.find(coord);
                        if (maskIt != mask->tiles.end() && views.size() < kBindlessSamplers) {
                            desc.maskIndex = static_cast<uint32_t>(views.size());
                            views.push_back(maskIt->second.view);
                        }
                    }
                }
                desc.blendMode = static_cast<uint32_t>(flipbookLayer_ == 0 ? layer.blendMode : BlendMode::Normal);
                desc.opacity = flipbookLayerOpacity(flipbookLayer_, layer.layerId, layer.opacity, onionId);
                desc.isClippingMask = flipbookLayer_ == 0 && layer.clippingMask ? 1u : 0u;
                blob.layers[blob.layerCount++] = desc;
            }
            if (views.empty()) {
                views.push_back(scratch_.view);
            }
            const bool stackComplete = blob.layerCount == static_cast<uint32_t>(selected.size());
            VkDescriptorSet set = allocateSet(bindlessLayout_);
            if (set == VK_NULL_HANDLE || !stackComplete) {
                continue;
            }
            std::vector<VkDescriptorImageInfo> images(views.size());
            for (size_t i = 0; i < views.size(); ++i) {
                images[i] = {sampler_, views[i], VK_IMAGE_LAYOUT_GENERAL};
            }
            VkDescriptorBufferInfo bufferInfo = {blobBuffer_, 0, VK_WHOLE_SIZE};
            VkDescriptorImageInfo outInfo = {VK_NULL_HANDLE, scratch_.view, VK_IMAGE_LAYOUT_GENERAL};
            VkWriteDescriptorSet writes[3] = {};
            writes[0] = {
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = set,
                .dstBinding = 0,
                .descriptorCount = static_cast<uint32_t>(images.size()),
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .pImageInfo = images.data(),
            };
            writes[1] = {
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = set,
                .dstBinding = 1,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                .pBufferInfo = &bufferInfo,
            };
            writes[2] = {
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = set,
                .dstBinding = 2,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                .pImageInfo = &outInfo,
            };
            vkUpdateDescriptorSets(vk_->device, 3, writes, 0, nullptr);
            if (scratch_.layout == VK_IMAGE_LAYOUT_GENERAL) {
                memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
            } else {
                VkAccessFlags scratchSrc = 0;
                VkPipelineStageFlags scratchStage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
                reuseSrc(scratch_.layout, scratchSrc, scratchStage);
                transition(cmd, scratch_, VK_IMAGE_LAYOUT_GENERAL,
                           scratchSrc, VK_ACCESS_SHADER_WRITE_BIT,
                           scratchStage, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
            }
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, bindlessPipe_);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, bindlessPipeLayout_, 0, 1, &set, 0, nullptr);
            CompositePush push{blobIndex};
            vkCmdPushConstants(cmd, bindlessPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
            vkCmdDispatch(cmd, 16, 16, 1);
            ++blobIndex;
        } else {
            VkAccessFlags scratchSrc = 0;
            VkAccessFlags clipSrc = 0;
            VkPipelineStageFlags scratchStage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
            VkPipelineStageFlags clipStage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
            reuseSrc(scratch_.layout, scratchSrc, scratchStage);
            reuseSrc(clip_.layout, clipSrc, clipStage);
            transition(cmd, scratch_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       scratchSrc, VK_ACCESS_TRANSFER_WRITE_BIT,
                       scratchStage, VK_PIPELINE_STAGE_TRANSFER_BIT);
            VkClearColorValue paper = {{bgR_, bgG_, bgB_, bgA_}};
            VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdClearColorImage(cmd, scratch_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &paper, 1, &range);
            scratch_.layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            transition(cmd, scratch_, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                       VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                       VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
            transition(cmd, clip_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       clipSrc, VK_ACCESS_TRANSFER_WRITE_BIT,
                       clipStage, VK_PIPELINE_STAGE_TRANSFER_BIT);
            VkClearColorValue zero{};
            vkCmdClearColorImage(cmd, clip_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &range);
            clip_.layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            transition(cmd, clip_, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                       VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                       VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

            bool stackComplete = true;
            uint32_t dispatched = 0;
            for (int index : selected) {
                const SparseRasterLayer& layer = layers_[static_cast<size_t>(index)];
                const TileHandle* tilePtr = resolveLayerTile(layer, coord);
                if (tilePtr == nullptr) {
                    stackComplete = false;
                    break;
                }
                VkImageView maskView = tilePtr->view;
                uint32_t hasMask = 0;
                if (flipbookLayer_ == 0 && layer.maskLayerId != kNoLayerId) {
                    const SparseRasterLayer* mask = findLayer(layer.maskLayerId);
                    if (mask != nullptr) {
                        auto maskIt = mask->tiles.find(coord);
                        if (maskIt != mask->tiles.end()) {
                            maskView = maskIt->second.view;
                            hasMask = 1;
                        }
                    }
                }
                VkDescriptorSet set = allocateSet(fallbackLayout_);
                if (set == VK_NULL_HANDLE) {
                    stackComplete = false;
                    break;
                }
                VkDescriptorImageInfo srcInfo = {sampler_, tilePtr->view, VK_IMAGE_LAYOUT_GENERAL};
                VkDescriptorImageInfo maskInfo = {sampler_, maskView, VK_IMAGE_LAYOUT_GENERAL};
                VkDescriptorImageInfo accumInfo = {VK_NULL_HANDLE, scratch_.view, VK_IMAGE_LAYOUT_GENERAL};
                VkDescriptorImageInfo clipInfo = {VK_NULL_HANDLE, clip_.view, VK_IMAGE_LAYOUT_GENERAL};
                VkWriteDescriptorSet writes[4] = {};
                writes[0] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0,
                             .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &srcInfo};
                writes[1] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 1,
                             .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &maskInfo};
                writes[2] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 2,
                             .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &accumInfo};
                writes[3] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 3,
                             .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &clipInfo};
                vkUpdateDescriptorSets(vk_->device, 4, writes, 0, nullptr);
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, fallbackPipe_);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, fallbackPipeLayout_, 0, 1, &set, 0, nullptr);
                FallbackPush push{
                    static_cast<uint32_t>(flipbookLayer_ == 0 ? layer.blendMode : BlendMode::Normal),
                    flipbookLayerOpacity(flipbookLayer_, layer.layerId, layer.opacity, onionId),
                    flipbookLayer_ == 0 && layer.clippingMask ? 1u : 0u,
                    hasMask,
                };
                vkCmdPushConstants(cmd, fallbackPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
                vkCmdDispatch(cmd, 16, 16, 1);
                ++dispatched;
                memoryBarrier(cmd, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                              VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
            }
            if (dispatched != static_cast<uint32_t>(selected.size())) {
                stackComplete = false;
            }
            if (!stackComplete) {
                continue;
            }
        }

        transition(cmd, scratch_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        const uint32_t originX = static_cast<uint32_t>(std::max(coord.tx, 0)) * TILE_SIZE;
        const uint32_t originY = static_cast<uint32_t>(std::max(coord.ty, 0)) * TILE_SIZE;
        if (originX >= canvasW_ || originY >= canvasH_) {
            flattened_.insert(coord);
            continue;
        }
        const uint32_t copyW = std::min(TILE_SIZE, canvasW_ - originX);
        const uint32_t copyH = std::min(TILE_SIZE, canvasH_ - originY);
        if (copyW > 0 && copyH > 0) {
            VkImageCopy region = {};
            region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.dstOffset = {static_cast<int32_t>(originX), static_cast<int32_t>(originY), 0};
            region.extent = {copyW, copyH, 1};
            vkCmdCopyImage(cmd, scratch_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           canvas.vkImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        }
        flattened_.insert(coord);
        memoryBarrier(cmd, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    }

    imageBarrier(
        cmd, canvas.vkImage,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
        VK_ACCESS_TRANSFER_WRITE_BIT, 0,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
        local, foreign
    );
    return true;
}

int LayerDocument::compositeVisible(
    VulkanContext& vk,
    SharedStrokeSurface& canvas,
    int eglFenceFd,
    int32_t visMinTx,
    int32_t visMinTy,
    int32_t visMaxTx,
    int32_t visMaxTy
) {
    auto releaseFence = [&eglFenceFd]() {
        if (eglFenceFd >= 0) {
            close(eglFenceFd);
            eglFenceFd = -1;
        }
    };
    if (!gpuReady_) {
        releaseFence();
        return -1;
    }
    if (!beginGpu(vk)) { releaseFence(); return -1; }
    VkCommandBufferBeginInfo begin = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    if (vkBeginCommandBuffer(cmd_, &begin) != VK_SUCCESS) {
        releaseFence();
        return -1;
    }
    const bool drew = recordComposite(cmd_, canvas, visMinTx, visMinTy, visMaxTx, visMaxTy);
    if (vkEndCommandBuffer(cmd_) != VK_SUCCESS) {
        releaseFence();
        return -1;
    }
    if (!drew) {
        releaseFence();
        return -1;
    }
    ReadbackJob unused;
    return submit(vk, cmd_, eglFenceFd, false, unused);
}

int LayerDocument::commitStroke(
    VulkanContext& vk,
    SharedStrokeSurface& stroke,
    SharedStrokeSurface& canvas,
    float minX,
    float minY,
    float maxX,
    float maxY,
    float masterOpacity,
    int eglFenceFd,
    int32_t visMinTx,
    int32_t visMinTy,
    int32_t visMaxTx,
    int32_t visMaxTy
) {
    if (!gpuReady_) return -1;
    SparseRasterLayer* layer = selectedLayer();
    if (layer == nullptr || stroke.vkImage == VK_NULL_HANDLE) {
        return compositeVisible(vk, canvas, eglFenceFd, visMinTx, visMinTy, visMaxTx, visMaxTy);
    }

    if (!beginGpu(vk)) { if (eglFenceFd >= 0) close(eglFenceFd); return -1; }
    TileRange tiles = tileRangeForAabb(minX, minY, maxX, maxY, canvasW_, canvasH_);
    std::vector<PlannedTile> planned;
    if (!tiles.empty()) {
        for (int32_t ty = tiles.minTy; ty <= tiles.maxTy; ++ty) {
            for (int32_t tx = tiles.minTx; tx <= tiles.maxTx; ++tx) {
                PlannedTile item;
                item.coord = {tx, ty};
                auto it = layer->tiles.find(item.coord);
                if (it == layer->tiles.end()) {
                    if (layer->alphaLock) continue;
                    item.existedBefore = false;
                } else {
                    item.existedBefore = true;
                    item.handle = it->second;
                }
                planned.push_back(item);
            }
        }
    }
    if (planned.empty()) {
        return compositeVisible(vk, canvas, eglFenceFd, visMinTx, visMinTy, visMaxTx, visMaxTy);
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

    const uint32_t foreign = vk.hasForeignQueueFamily ? VK_QUEUE_FAMILY_FOREIGN_EXT : VK_QUEUE_FAMILY_IGNORED;
    const uint32_t local = vk.hasForeignQueueFamily ? vk.graphicsComputeQueueFamily : VK_QUEUE_FAMILY_IGNORED;
    const float opacity = std::clamp(masterOpacity, 0.f, 1.f);
    int lastFd = -1;
    size_t cursor = 0;
    bool firstBatch = true;
    while (cursor < planned.size()) {
        if (!firstBatch) {
            if (!beginGpu(vk)) { if (eglFenceFd >= 0) close(eglFenceFd); return lastFd; }
        }
        firstBatch = false;
        size_t snapshots = 0;
        size_t end = cursor;
        while (end < planned.size()) {
            const size_t need = planned[end].existedBefore ? 2u : 1u;
            if (end > cursor && snapshots + need > kMaxSnapshots) break;
            snapshots += need;
            ++end;
        }
        const bool last = end == planned.size();

        VkCommandBufferBeginInfo begin = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        };
        if (vkBeginCommandBuffer(cmd_, &begin) != VK_SUCCESS) {
            undo_.appendReadback(serial, {}, true);
            return lastFd;
        }

        imageBarrier(cmd_, stroke.vkImage, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                     0, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                     VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, foreign, local);

        std::vector<PlannedTile> batch;
        for (size_t i = cursor; i < end; ++i) {
            PlannedTile item = planned[i];
            if (!item.existedBefore) {
                item.handle = layer->getOrCreateTile(item.coord, pool_, cmd_);
            }
            if (!item.handle.valid()) continue;
            pool_.noteUse(item.handle, serial);
            auto live = layer->tiles.find(item.coord);
            if (live != layer->tiles.end()) {
                item.handle = live->second;
            }
            batch.push_back(item);
            flattened_.erase(item.coord);
        }

        ReadbackJob job;
        job.serial = serial;
        job.layerId = layer->layerId;
        job.markReady = last;
        size_t stagingCursor = 0;
        for (const PlannedTile& item : batch) {
            Snap snap;
            snap.coord = item.coord;
            snap.existedBefore = item.existedBefore;
            if (item.existedBefore && stagingCursor + TILE_BYTE_SIZE <= static_cast<size_t>(kMaxSnapshots) * TILE_BYTE_SIZE) {
                snap.beforeOff = stagingCursor;
                VkBufferImageCopy region = {};
                region.bufferOffset = stagingCursor;
                region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                region.imageExtent = {TILE_SIZE, TILE_SIZE, 1};
                vkCmdCopyImageToBuffer(cmd_, item.handle.image, VK_IMAGE_LAYOUT_GENERAL, stagingBuffer_, 1, &region);
                stagingCursor += TILE_BYTE_SIZE;
            }
            job.snaps.push_back(snap);
        }
        memoryBarrier(cmd_, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

        vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_COMPUTE, commitPipe_);
        for (const PlannedTile& item : batch) {
            VkDescriptorSet set = allocateSet(commitLayout_);
            if (set == VK_NULL_HANDLE) {
                continue;
            }
            VkDescriptorImageInfo tileInfo = {VK_NULL_HANDLE, item.handle.view, VK_IMAGE_LAYOUT_GENERAL};
            VkDescriptorImageInfo strokeInfo = {sampler_, stroke.vkImageView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkWriteDescriptorSet writes[2] = {};
            writes[0] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0,
                         .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &tileInfo};
            writes[1] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 1,
                         .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &strokeInfo};
            vkUpdateDescriptorSets(vk.device, 2, writes, 0, nullptr);
            vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_COMPUTE, commitPipeLayout_, 0, 1, &set, 0, nullptr);
            CommitPush push{
                item.coord.tx * static_cast<int32_t>(TILE_SIZE),
                item.coord.ty * static_cast<int32_t>(TILE_SIZE),
                static_cast<int32_t>(canvasW_),
                static_cast<int32_t>(canvasH_),
                layer->alphaLock ? 1u : 0u,
                opacity,
                eraseStrokes_ ? 1u : 0u,
            };
            vkCmdPushConstants(cmd_, commitPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
            vkCmdDispatch(cmd_, 32, 32, 1);
        }
        memoryBarrier(cmd_, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        for (size_t i = 0; i < batch.size(); ++i) {
            if (stagingCursor + TILE_BYTE_SIZE > static_cast<size_t>(kMaxSnapshots) * TILE_BYTE_SIZE) break;
            job.snaps[i].afterOff = stagingCursor;
            VkBufferImageCopy region = {};
            region.bufferOffset = stagingCursor;
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {TILE_SIZE, TILE_SIZE, 1};
            vkCmdCopyImageToBuffer(cmd_, batch[i].handle.image, VK_IMAGE_LAYOUT_GENERAL, stagingBuffer_, 1, &region);
            stagingCursor += TILE_BYTE_SIZE;
        }

        if (last) {
            memoryBarrier(cmd_, VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT,
                          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
            recordComposite(cmd_, canvas, visMinTx, visMinTy, visMaxTx, visMaxTy);
        }

        imageBarrier(cmd_, stroke.vkImage, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
                     VK_ACCESS_SHADER_READ_BIT, 0, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                     VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, local, foreign);
        vkEndCommandBuffer(cmd_);
        lastFd = submit(vk, cmd_, eglFenceFd, true, std::move(job));
        eglFenceFd = -1;
        cursor = end;
    }
    return lastFd;
}

bool LayerDocument::applyCommand(VulkanContext& vk, const StrokeUndoCommand& cmd, bool useBefore) {
    SparseRasterLayer* layer = findLayer(cmd.targetLayerId);
    if (layer == nullptr) return false;
    if (!beginGpu(vk)) return false;
    VkCommandBufferBeginInfo begin = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    if (vkBeginCommandBuffer(cmd_, &begin) != VK_SUCCESS) return false;
    size_t stagingCursor = 0;
    for (const CompressedTileDelta& delta : cmd.tileDeltas) {
        const bool wantBytes = useBefore ? delta.existedBefore : delta.existsAfter;
        flattened_.erase(delta.coord);
        if (!wantBytes) {
            layer->removeTile(delta.coord, pool_);
            continue;
        }
        std::vector<uint8_t> pixels(TILE_BYTE_SIZE);
        const bool loaded = useBefore
            ? UndoRedoManager::loadTileBytes(delta.beforeLz4, delta.beforeRaw, pixels.data())
            : UndoRedoManager::loadTileBytes(delta.afterLz4, delta.afterRaw, pixels.data());
        if (!loaded) {
            layer->removeTile(delta.coord, pool_);
            continue;
        }
        if (stagingCursor + TILE_BYTE_SIZE > static_cast<size_t>(kMaxSnapshots) * TILE_BYTE_SIZE) {
            break;
        }
        std::memcpy(stagingMapped_ + stagingCursor, pixels.data(), TILE_BYTE_SIZE);
        TileHandle handle = layer->getOrCreateTile(delta.coord, pool_, cmd_);
        if (!handle.valid()) continue;
        pool_.noteUse(handle, 0);
        memoryBarrier(cmd_, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkBufferImageCopy region = {};
        region.bufferOffset = stagingCursor;
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {TILE_SIZE, TILE_SIZE, 1};
        vkCmdCopyBufferToImage(cmd_, stagingBuffer_, handle.image, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
        stagingCursor += TILE_BYTE_SIZE;
    }
    vkEndCommandBuffer(cmd_);
    ReadbackJob unused;
    submit(vk, cmd_, -1, false, unused);
    if (gpuFaulted()) return false;
    ++generation_;
    return true;
}

bool LayerDocument::undo(VulkanContext& vk) {
    if (!gpuReady_) return false;
    uint64_t serial = 0;
    if (!undo_.backSerial(false, serial)) return false;
    if (!undo_.waitUntilReady(serial)) return false;
    StrokeUndoCommand cmd;
    if (!undo_.copyBack(false, cmd)) return false;
    if (!applyCommand(vk, cmd, true)) return false;
    journalCommand(cmd, false);
    undo_.commitUndoPop();
    return true;
}

bool LayerDocument::redo(VulkanContext& vk) {
    if (!gpuReady_) return false;
    uint64_t serial = 0;
    if (!undo_.backSerial(true, serial)) return false;
    if (!undo_.waitUntilReady(serial)) return false;
    StrokeUndoCommand cmd;
    if (!undo_.copyBack(true, cmd)) return false;
    if (!applyCommand(vk, cmd, false)) return false;
    journalCommand(cmd, true);
    undo_.commitRedoPop();
    return true;
}

int LayerDocument::packHistory() const {
    const int undoCount = static_cast<int>(std::min(undo_.undoCount(), static_cast<size_t>(65535)));
    const int redoCount = static_cast<int>(std::min(undo_.redoCount(), static_cast<size_t>(65535)));
    return undoCount | (redoCount << 16);
}

int LayerDocument::copyLayers(int* out, int capacityInts) const {
    if (out == nullptr || capacityInts < 5) return 0;
    const int stride = 5;
    const int maxLayers = capacityInts / stride;
    int written = 0;
    for (int i = static_cast<int>(layers_.size()) - 1; i >= 0 && written < maxLayers; --i) {
        const SparseRasterLayer& layer = layers_[static_cast<size_t>(i)];
        int flags = 0;
        if (layer.visible) flags |= 1;
        if (layer.alphaLock) flags |= 2;
        if (layer.clippingMask) flags |= 4;
        if (static_cast<size_t>(i) == selected_) flags |= 8;
        const int base = written * stride;
        out[base] = static_cast<int>(layer.layerId);
        out[base + 1] = flags;
        out[base + 2] = static_cast<int>(layer.blendMode);
        float opacity = layer.opacity;
        int bits = 0;
        static_assert(sizeof(bits) == sizeof(opacity), "float bits");
        std::memcpy(&bits, &opacity, sizeof(bits));
        out[base + 3] = bits;
        out[base + 4] = static_cast<int>(std::min(layer.tiles.size(), static_cast<size_t>(1000000)));
        ++written;
    }
    return written;
}

uint32_t LayerDocument::addLayer() {
    const size_t cap = std::min<size_t>(maxLayers_, static_cast<size_t>(kMaxDocumentLayers));
    if (layers_.size() >= cap) return 0;
    const size_t insertAt = std::min(selected_ + 1, layers_.size());
    layers_.insert(layers_.begin() + static_cast<std::ptrdiff_t>(insertAt), SparseRasterLayer(nextLayerId_++));
    layers_[insertAt].name = "Layer " + std::to_string(layers_[insertAt].layerId);
    selected_ = insertAt;
    if (flipbookLayer_ != 0) flipbookLayer_ = layers_[selected_].layerId;
    invalidateFlattened();
    touchDocumentMeta();
    return layers_[selected_].layerId;
}

bool LayerDocument::deleteLayer(uint32_t id) {
    if (gpuFaulted()) return false;
    if (layers_.size() <= 1) return false;
    const int index = layerStorageIndex(id);
    if (index < 0) return false;
    if (gpuReady_ && vk_ != nullptr && !beginGpu(*vk_)) return false;
    freeLayerTiles(layers_[static_cast<size_t>(index)]);
    undo_.eraseLayer(id);
    layers_.erase(layers_.begin() + index);
    if (selected_ >= layers_.size()) selected_ = layers_.size() - 1;
    if (flipbookLayer_ == id) flipbookLayer_ = layers_[selected_].layerId;
    if (flipbookLayer_ != 0) {
        const int previewIndex = layerStorageIndex(flipbookLayer_);
        if (previewIndex >= 0) selected_ = static_cast<size_t>(previewIndex);
    }
    if (store_.isOpen()) {
        store_.removeLayer(id);
    }
    invalidateFlattened();
    touchDocumentMeta();
    return true;
}

bool LayerDocument::selectLayer(uint32_t id) {
    const int index = layerStorageIndex(id);
    if (index < 0) return false;
    selected_ = static_cast<size_t>(index);
    if (flipbookLayer_ != 0 && flipbookLayer_ != id) {
        flipbookLayer_ = id;
        invalidateFlattened();
    }
    ++generation_;
    return true;
}

bool LayerDocument::setFlipbookLayer(uint32_t id, bool onionSkin) {
    if (id != 0 && layerStorageIndex(id) < 0) return false;
    if (flipbookLayer_ == 0 && id != 0 && selected_ < layers_.size())
        flipbookPreviousLayer_ = layers_[selected_].layerId;
    if (id == 0 && flipbookLayer_ != 0) {
        const int previous = layerStorageIndex(flipbookPreviousLayer_);
        if (previous >= 0) selected_ = static_cast<size_t>(previous);
        flipbookPreviousLayer_ = 0;
    } else if (id != 0) selected_ = static_cast<size_t>(layerStorageIndex(id));
    const bool nextOnion = id != 0 && onionSkin;
    if (flipbookLayer_ != id || flipbookOnion_ != nextOnion) {
        flipbookLayer_ = id;
        flipbookOnion_ = nextOnion;
        invalidateFlattened();
    }
    ++generation_;
    return true;
}

bool LayerDocument::moveLayer(uint32_t id, int hudDelta) {
    const int storage = layerStorageIndex(id);
    if (storage < 0 || hudDelta == 0) return false;
    const int count = static_cast<int>(layers_.size());
    const int neighbor = storage - hudDelta;
    if (neighbor < 0 || neighbor >= count) return false;
    std::swap(layers_[static_cast<size_t>(storage)], layers_[static_cast<size_t>(neighbor)]);
    selected_ = static_cast<size_t>(layerStorageIndex(id));
    if (flipbookLayer_ != 0) flipbookLayer_ = id;
    invalidateFlattened();
    touchDocumentMeta();
    return true;
}

bool LayerDocument::setVisible(uint32_t id, bool visible) {
    SparseRasterLayer* layer = findLayer(id);
    if (layer == nullptr) return false;
    layer->visible = visible;
    invalidateFlattened();
    touchDocumentMeta();
    return true;
}

bool LayerDocument::setAlphaLock(uint32_t id, bool locked) {
    SparseRasterLayer* layer = findLayer(id);
    if (layer == nullptr) return false;
    layer->alphaLock = locked;
    ++generation_;
    touchDocumentMeta();
    return true;
}

bool LayerDocument::setClipping(uint32_t id, bool clipping) {
    SparseRasterLayer* layer = findLayer(id);
    if (layer == nullptr) return false;
    layer->clippingMask = clipping;
    invalidateFlattened();
    touchDocumentMeta();
    return true;
}

bool LayerDocument::setOpacity(uint32_t id, float opacity) {
    SparseRasterLayer* layer = findLayer(id);
    if (layer == nullptr) return false;
    layer->opacity = std::clamp(opacity, 0.f, 1.f);
    invalidateFlattened();
    touchDocumentMeta();
    return true;
}

bool LayerDocument::setBlendMode(uint32_t id, uint32_t mode) {
    SparseRasterLayer* layer = findLayer(id);
    if (layer == nullptr) return false;
    if (mode >= static_cast<uint32_t>(BlendMode::Count)) return false;
    layer->blendMode = static_cast<BlendMode>(mode);
    invalidateFlattened();
    touchDocumentMeta();
    return true;
}

void LayerDocument::journalCommand(const StrokeUndoCommand& cmd, bool useAfter) {
    if (!store_.isOpen()) return;
    for (const CompressedTileDelta& delta : cmd.tileDeltas) {
        const bool keep = useAfter ? delta.existsAfter : delta.existedBefore;
        const std::vector<char>& lz4 = useAfter ? delta.afterLz4 : delta.beforeLz4;
        const std::vector<uint8_t>& raw = useAfter ? delta.afterRaw : delta.beforeRaw;
        if (!keep) {
            store_.removeTile(cmd.targetLayerId, delta.coord.tx, delta.coord.ty);
            continue;
        }
        if (!lz4.empty()) {
            store_.putTileLz4(cmd.targetLayerId, delta.coord.tx, delta.coord.ty, lz4);
            continue;
        }
        if (!raw.empty()) {
            std::vector<char> compressed = UndoRedoManager::compressTileRaw(raw.data());
            if (!compressed.empty()) {
                store_.putTileLz4(cmd.targetLayerId, delta.coord.tx, delta.coord.ty, std::move(compressed));
            }
        }
    }
}

void LayerDocument::touchDocumentMeta() {
    if (!store_.isOpen()) return;
    store_.setLayers(snapshotLayers());
}

std::vector<LayerRecord> LayerDocument::snapshotLayers() const {
    std::vector<LayerRecord> records;
    records.reserve(layers_.size());
    for (const SparseRasterLayer& layer : layers_) {
        LayerRecord record;
        record.id = layer.layerId;
        record.name = layer.name.empty() ? "Layer " + std::to_string(layer.layerId) : layer.name;
        record.opacity = layer.opacity;
        record.blendMode = layer.blendMode;
        record.visible = layer.visible;
        record.alphaLock = layer.alphaLock;
        record.clippingMask = layer.clippingMask;
        record.maskLayerId = layer.maskLayerId;
        records.push_back(std::move(record));
    }
    return records;
}

void LayerDocument::applyBackground(const std::string& hexText) {
    std::string hex = hexText;
    if (!hex.empty() && hex[0] == '#') {
        hex.erase(hex.begin());
    }
    auto paper = [&] {
        bgR_ = kPaperR;
        bgG_ = kPaperG;
        bgB_ = kPaperB;
        bgA_ = kPaperA;
    };
    if (hex == "F0EDEA" || hex.size() != 6) {
        paper();
        return;
    }
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    float linear[3];
    for (int channel = 0; channel < 3; ++channel) {
        const int hi = nib(hex[static_cast<size_t>(channel * 2)]);
        const int lo = nib(hex[static_cast<size_t>(channel * 2 + 1)]);
        if (hi < 0 || lo < 0) {
            paper();
            return;
        }
        const float srgb = ((hi << 4) | lo) / 255.f;
        linear[channel] = (srgb <= 0.04045f) ? (srgb / 12.92f) : std::pow((srgb + 0.055f) / 1.055f, 2.4f);
    }
    bgR_ = linear[0];
    bgG_ = linear[1];
    bgB_ = linear[2];
    bgA_ = 1.f;
}

void LayerDocument::uploadDecodedTiles(VulkanContext& vk, const std::vector<std::pair<uint32_t, TileCoord>>& tiles) {
    if (!gpuReady_ || tiles.empty() || stagingMapped_ == nullptr || cmd_ == VK_NULL_HANDLE) {
        return;
    }
    constexpr size_t kBatch = 16;
    for (size_t cursor = 0; cursor < tiles.size(); cursor += kBatch) {
        const size_t end = std::min(tiles.size(), cursor + kBatch);
        if (!beginGpu(vk)) return;
        VkCommandBufferBeginInfo begin = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        };
        if (vkBeginCommandBuffer(cmd_, &begin) != VK_SUCCESS) {
            return;
        }
        size_t staging = 0;
        for (size_t i = cursor; i < end; ++i) {
            if (staging + TILE_BYTE_SIZE > static_cast<size_t>(kMaxSnapshots) * TILE_BYTE_SIZE) {
                break;
            }
            std::vector<char> lz4;
            const uint32_t layerId = tiles[i].first;
            const TileCoord coord = tiles[i].second;
            if (!store_.readTileLz4(layerId, coord.tx, coord.ty, lz4)) {
                continue;
            }
            if (!UndoRedoManager::decompressTileRaw(lz4, stagingMapped_ + staging)) {
                continue;
            }
            SparseRasterLayer* layer = findLayer(layerId);
            if (layer == nullptr) {
                continue;
            }
            TileHandle handle = layer->getOrCreateTile(coord, pool_, cmd_);
            if (!handle.valid()) {
                continue;
            }
            VkBufferImageCopy region = {};
            region.bufferOffset = staging;
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {TILE_SIZE, TILE_SIZE, 1};
            vkCmdCopyBufferToImage(cmd_, stagingBuffer_, handle.image, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
            staging += TILE_BYTE_SIZE;
        }
        if (vkEndCommandBuffer(cmd_) != VK_SUCCESS) {
            return;
        }
        ReadbackJob unused;
        submit(vk, cmd_, -1, false, unused);
    }
}

bool LayerDocument::bindProject(const std::string& directory) {
    if (gpuFaulted()) return false;
    if (store_.isOpen() && !flushPendingSaves(nullptr, 0)) return false;
    if (!store_.open(directory)) {
        return false;
    }
    const DocumentManifest manifest = store_.manifest();
    if (manifest.width == 0 || manifest.height == 0) {
        store_.close();
        return false;
    }
    flipbookLayer_ = 0;
    flipbookPreviousLayer_ = 0;
    flipbookOnion_ = false;
    boundW_ = manifest.width;
    boundH_ = manifest.height;
    applyBackground(manifest.backgroundColor);
    maxLayers_ = std::min(static_cast<uint32_t>(kMaxDocumentLayers), std::max(1u, manifest.maxLayers));
    needsRestore_ = true;
    return true;
}

void LayerDocument::restorePending(VulkanContext& vk) {
    if (!needsRestore_ || !gpuReady_) {
        return;
    }
    if (!beginGpu(vk)) return;
    needsRestore_ = false;
    for (SparseRasterLayer& layer : layers_) {
        freeLayerTiles(layer);
    }
    undo_.clear();
    const DocumentManifest manifest = store_.manifest();
    canvasW_ = manifest.width;
    canvasH_ = manifest.height;
    boundW_ = manifest.width;
    boundH_ = manifest.height;
    applyBackground(manifest.backgroundColor);
    layers_.clear();
    nextLayerId_ = 1;
    std::vector<std::pair<uint32_t, TileCoord>> pending;
    for (const LayerRecord& rec : manifest.layers) {
        if (layers_.size() >= maxLayers_) break;
        SparseRasterLayer layer(rec.id);
        layer.name = rec.name.empty() ? "Layer " + std::to_string(rec.id) : rec.name;
        layer.opacity = rec.opacity;
        layer.blendMode = rec.blendMode;
        layer.visible = rec.visible;
        layer.alphaLock = rec.alphaLock;
        layer.clippingMask = rec.clippingMask;
        layer.maskLayerId = rec.maskLayerId;
        nextLayerId_ = std::max(nextLayerId_, rec.id + 1);
        for (const TileCoord& coord : rec.activeTiles) {
            pending.push_back({rec.id, coord});
        }
        layers_.push_back(std::move(layer));
    }
    if (layers_.empty()) {
        layers_.emplace_back(nextLayerId_++);
        layers_.back().name = "Layer 1";
    }
    selected_ = layers_.size() - 1;
    uploadDecodedTiles(vk, pending);
    flattened_.clear();
    ++generation_;
}

bool LayerDocument::flushPendingSaves(const uint8_t* thumbnail, size_t thumbnailBytes) {
    waitForWorkerIdle();
    if (gpuFaulted()) return false;
    if (thumbnail != nullptr && thumbnailBytes > 0) {
        store_.setThumbnail(thumbnail, thumbnailBytes);
    }
    return store_.isOpen() && store_.flush();
}

bool LayerDocument::retireDocument(const uint8_t* thumbnail, size_t thumbnailBytes) {
    if (!flushPendingSaves(thumbnail, thumbnailBytes)) return false;
    if (gpuReady_ && vk_ != nullptr) {
        if (!beginGpu(*vk_)) return false;
        for (SparseRasterLayer& layer : layers_) {
            freeLayerTiles(layer);
        }
    }
    undo_.clear();
    store_.close();
    layers_.clear();
    nextLayerId_ = 1;
    layers_.emplace_back(nextLayerId_++);
    layers_.back().name = "Layer 1";
    selected_ = 0;
    flipbookLayer_ = 0;
    flipbookPreviousLayer_ = 0;
    flipbookOnion_ = false;
    boundW_ = 0;
    boundH_ = 0;
    canvasW_ = 0;
    canvasH_ = 0;
    needsRestore_ = false;
    maxLayers_ = static_cast<uint32_t>(kMaxDocumentLayers);
    flattened_.clear();
    ++generation_;
    return true;
}

bool LayerDocument::exportArtdoc(const std::string& zipPath) {
    if (!store_.isOpen()) return false;
    waitForWorkerIdle();
    if (gpuFaulted()) return false;
    return store_.exportZip(zipPath);
}

bool LayerDocument::exportPng(const std::string& pngPath) {
    if (!store_.isOpen()) return false;
    waitForWorkerIdle();
    if (gpuFaulted()) return false;
    if (!store_.flush()) return false;
    return store_.exportPng(pngPath);
}

bool LayerDocument::exportFlipbookFramePng(uint32_t layerId, const std::string& expectedDirectory, const std::string& pngPath) {
    if (!store_.isOpen() || expectedDirectory.empty() || store_.directory() != expectedDirectory ||
        layerId == 0 || flipbookLayer_ != layerId) return false;
    waitForWorkerIdle();
    if (gpuFaulted()) return false;
    if (!store_.flush()) return false;
    return store_.exportFlipbookFramePng(layerId, pngPath);
}

bool LayerDocument::checkFlipbookSequence(const std::string& expectedDirectory,
    const std::vector<uint32_t>& frameIds, uint32_t generation) const {
    if (!store_.isOpen() || expectedDirectory.empty() || store_.directory() != expectedDirectory ||
        frameIds.empty() || frameIds.size() > static_cast<size_t>(kMaxDocumentLayers)) return false;
    std::vector<uint32_t> actual;
    actual.reserve(layers_.size());
    for (const auto& layer : layers_) actual.push_back(layer.layerId);
    return flipbookSequenceMatches(actual, frameIds, flipbookLayer_, generation_, generation);
}

bool LayerDocument::prepareFlipbookSequence(const std::string& expectedDirectory,
    const std::vector<uint32_t>& frameIds, uint32_t& generation) {
    if (!checkFlipbookSequence(expectedDirectory, frameIds, generation_)) return false;
    waitForWorkerIdle();
    if (gpuFaulted()) return false;
    if (!store_.flush()) return false;
    generation = generation_;
    return true;
}

bool LayerDocument::exportFlipbookSequenceFramePng(uint32_t layerId, const std::string& expectedDirectory,
    const std::vector<uint32_t>& frameIds, uint32_t generation, const std::string& pngPath) {
    if (!checkFlipbookSequence(expectedDirectory, frameIds, generation) ||
        std::find(frameIds.begin(), frameIds.end(), layerId) == frameIds.end()) return false;
    waitForWorkerIdle();
    if (gpuFaulted()) return false;
    if (!store_.flush()) return false;
    return store_.exportFlipbookFramePng(layerId, pngPath);
}

std::string LayerDocument::manifestJson() const {
    if (!store_.isOpen()) return {};
    return store_.manifestJson();
}

std::vector<uint8_t> LayerDocument::renderPreviewRgba(int edge) const {
    if (!store_.isOpen()) return {};
    return store_.renderRgba(edge);
}

bool LayerDocument::sampleLinear(float x, float y, float& r, float& g, float& b, float& a) const {
    if (!store_.isOpen()) return false;
    return store_.sampleLinear(x, y, r, g, b, a);
}

bool LayerDocument::setTitle(const std::string& title) {
    if (!store_.isOpen() || title.empty()) return false;
    DocumentManifest meta = store_.manifest();
    meta.title = title;
    store_.setManifestMeta(meta);
    return true;
}

bool LayerDocument::renameLayer(uint32_t id, const std::string& name) {
    SparseRasterLayer* layer = findLayer(id);
    if (layer == nullptr || name.empty()) return false;
    layer->name = name;
    ++generation_;
    touchDocumentMeta();
    return true;
}

uint32_t LayerDocument::duplicateLayer(VulkanContext& vk, uint32_t id) {
    const size_t cap = std::min<size_t>(maxLayers_, static_cast<size_t>(kMaxDocumentLayers));
    if (!gpuReady_ || layers_.size() >= cap) return 0;
    const int index = layerStorageIndex(id);
    if (index < 0) return 0;
    const SparseRasterLayer& source = layers_[static_cast<size_t>(index)];
    const std::string copiedName = source.name.empty() ? "Layer" : source.name;
    const float opacity = source.opacity;
    const BlendMode blend = source.blendMode;
    const bool visible = source.visible;
    const bool alphaLock = source.alphaLock;
    const bool clipping = source.clippingMask;
    const uint32_t mask = source.maskLayerId;
    std::vector<TileCoord> coords;
    coords.reserve(source.tiles.size());
    for (const auto& entry : source.tiles) {
        coords.push_back(entry.first);
    }
    waitForWorkerIdle();
    if (gpuFaulted()) return 0;
    if (store_.isOpen()) {
        store_.flush();
    }
    const size_t insertAt = std::min(static_cast<size_t>(index) + 1, layers_.size());
    layers_.insert(layers_.begin() + static_cast<std::ptrdiff_t>(insertAt), SparseRasterLayer(nextLayerId_++));
    SparseRasterLayer& dest = layers_[insertAt];
    dest.name = copiedName + " copy";
    dest.opacity = opacity;
    dest.blendMode = blend;
    dest.visible = visible;
    dest.alphaLock = alphaLock;
    dest.clippingMask = clipping;
    dest.maskLayerId = mask;
    selected_ = insertAt;
    if (flipbookLayer_ != 0) flipbookLayer_ = dest.layerId;
    std::vector<std::pair<uint32_t, TileCoord>> pending;
    for (const TileCoord& coord : coords) {
        std::vector<char> lz4;
        if (!store_.readTileLz4(id, coord.tx, coord.ty, lz4)) continue;
        store_.putTileLz4(dest.layerId, coord.tx, coord.ty, lz4);
        pending.push_back({dest.layerId, coord});
    }
    uploadDecodedTiles(vk, pending);
    invalidateFlattened();
    touchDocumentMeta();
    return dest.layerId;
}
