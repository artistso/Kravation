#include "animation/cel_vulkan_upload.h"
#include "animation/cel_vulkan_readback.h"
#include "animation/cel_vulkan_readback_batch.h"
#include "animation/cel_vulkan_batch.h"
#include "animation/cel_vulkan_sink.h"
#include "animation/cel_vulkan_publication.h"
#include "animation/cel_workspace_session.h"
#include "animation/cel_gpu_workspace.h"
#include "animation/cel_vulkan_stage.h"
#include "animation/cel_vulkan_stroke.h"
#include "animation/cel_vulkan_blank.h"
#include "animation/cel_vulkan_composite.h"
#include "layers/tile_types.h"
#include "layers/stroke_commit_commands.h"
#include "layers/composite_tile_copy.h"
#include "core/vulkan_queue_sync.h"
#include <vulkan/vulkan.h>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>
#include <vector>

using namespace animation;
static std::atomic_uint errors{0};
static VKAPI_ATTR VkBool32 VKAPI_CALL diagnostic(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* data, void*) {
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
        ++errors; std::fprintf(stderr, "Vulkan validation: %s\n", data->pMessage);
    }
    return VK_FALSE;
}
static uint32_t memoryType(VkPhysicalDevice physical, uint32_t bits, VkMemoryPropertyFlags flags) {
    VkPhysicalDeviceMemoryProperties properties{}; vkGetPhysicalDeviceMemoryProperties(physical, &properties);
    for (uint32_t i = 0; i < properties.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (properties.memoryTypes[i].propertyFlags & flags) == flags) return i;
    assert(false && "required memory type absent"); return 0;
}
struct Buffer { VkBuffer buffer{}; VkDeviceMemory memory{}; void* mapped{}; };
static Buffer makeHostBuffer(VkPhysicalDevice physical, VkDevice device, VkBufferUsageFlags usage, VkDeviceSize size) {
    Buffer b;
    VkBufferCreateInfo info{}; info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = size; info.usage = usage; info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    assert(vkCreateBuffer(device, &info, nullptr, &b.buffer) == VK_SUCCESS);
    VkMemoryRequirements req{}; vkGetBufferMemoryRequirements(device, b.buffer, &req);
    VkMemoryAllocateInfo alloc{}; alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO; alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = memoryType(physical, req.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    assert(vkAllocateMemory(device, &alloc, nullptr, &b.memory) == VK_SUCCESS);
    assert(vkBindBufferMemory(device, b.buffer, b.memory, 0) == VK_SUCCESS);
    assert(vkMapMemory(device, b.memory, 0, size, 0, &b.mapped) == VK_SUCCESS);
    return b;
}
struct Image { VkImage image{}; VkDeviceMemory memory{}; };
static Image makeImage(VkPhysicalDevice physical, VkDevice device, std::uint32_t width = 256, std::uint32_t height = 256) {
    Image image;
    VkImageCreateInfo info{}; info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.imageType = VK_IMAGE_TYPE_2D; info.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    info.extent = {width, height, 1}; info.mipLevels = 1; info.arrayLayers = 1; info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE; info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    assert(vkCreateImage(device, &info, nullptr, &image.image) == VK_SUCCESS);
    VkMemoryRequirements req{}; vkGetImageMemoryRequirements(device, image.image, &req);
    VkMemoryAllocateInfo alloc{}; alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    alloc.allocationSize = req.size; alloc.memoryTypeIndex = memoryType(physical, req.memoryTypeBits, 0);
    assert(vkAllocateMemory(device, &alloc, nullptr, &image.memory) == VK_SUCCESS);
    assert(vkBindImageMemory(device, image.image, image.memory, 0) == VK_SUCCESS);
    return image;
}
// This publisher simulates renderer ownership and explicit retirement. It does
// not draw or represent the Android renderer's threading/interop behavior.
struct TestPublisher final : CelVulkanPublisher {
    CelVulkanImageSet visible, retired;
    CelUploadInfo info{};
    bool reject = false;
    bool install(const CelUploadInfo& next, CelVulkanImageSet& ready) noexcept override {
        if (reject || !retired.vacant()) return false;
        retired.swap(visible); visible.swap(ready); info = next;
        return true;
    }
};
static std::vector<std::uint8_t> encodeTile(const std::uint8_t* bytes) {
    std::vector<std::uint8_t> encoded(LZ4_compressBound(TILE_BYTE_SIZE));
    const int n = LZ4_compress_default(reinterpret_cast<const char*>(bytes), reinterpret_cast<char*>(encoded.data()),
        static_cast<int>(TILE_BYTE_SIZE), static_cast<int>(encoded.size()));
    assert(n > 0); encoded.resize(static_cast<std::size_t>(n)); return encoded;
}
static void verifyImage(VkPhysicalDevice physical, VkDevice device, VkQueue queue, VkCommandPool pool,
                        VkImage image, const std::uint8_t* expected) {
    Buffer output = makeHostBuffer(physical, device, VK_BUFFER_USAGE_TRANSFER_DST_BIT, TILE_BYTE_SIZE);
    VkCommandBufferAllocateInfo alloc{}; alloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    alloc.commandPool = pool; alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; alloc.commandBufferCount = 1;
    VkCommandBuffer cmd{}; assert(vkAllocateCommandBuffers(device, &alloc, &cmd) == VK_SUCCESS);
    VkCommandBufferBeginInfo begin{}; begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT; assert(vkBeginCommandBuffer(cmd, &begin) == VK_SUCCESS);
    VkBufferImageCopy copy{}; copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; copy.imageExtent = {256, 256, 1};
    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_GENERAL, output.buffer, 1, &copy);
    VkBufferMemoryBarrier barrier{}; barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.buffer = output.buffer; barrier.size = VK_WHOLE_SIZE;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &barrier, 0, nullptr);
    assert(vkEndCommandBuffer(cmd) == VK_SUCCESS);
    VkFenceCreateInfo fi{}; fi.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence fence{}; assert(vkCreateFence(device, &fi, nullptr, &fence) == VK_SUCCESS);
    VkSubmitInfo submit{}; submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO; submit.commandBufferCount = 1; submit.pCommandBuffers = &cmd;
    assert(vkQueueSubmit(queue, 1, &submit, fence) == VK_SUCCESS);
    assert(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX) == VK_SUCCESS);
    assert(std::memcmp(output.mapped, expected, TILE_BYTE_SIZE) == 0);
    vkDestroyFence(device, fence, nullptr);
    vkUnmapMemory(device, output.memory); vkDestroyBuffer(device, output.buffer, nullptr); vkFreeMemory(device, output.memory, nullptr);
    vkFreeCommandBuffers(device, pool, 1, &cmd);
}
// Exercise the completed, host-visible readback bytes through offline storage.
static void testReadbackToStorage(const std::uint8_t* bytes) {
    char temp[] = "/tmp/kravation-gpu-readback-XXXXXX"; assert(mkdtemp(temp));
    std::filesystem::path root(temp);
    ProjectIndex index; index.width = 512; index.height = 256; index.settings = {2, 24, 1};
    index.tracks = {{1, "Ink", {}}};
    assert(commitCelProject(root, index) == CommitResult::Committed);
    auto editor = CelEditSession::open(root);
    assert(editor && editor->createCel(10) && editor->setExposure(1, 0, 1, 10));
    assert(editor->commit() == EditCommitResult::Committed); editor.reset();
    auto work = CelWorkspaceSession::open(root, 1, 0); assert(work);
    CelReadbackToken token; assert(work->captureReadbackToken(token));
    assert(work->stageReadback(token, {{0, 0, 101, bytes, TILE_BYTE_SIZE},
                                      {1, 0, 102, bytes + TILE_BYTE_SIZE, TILE_BYTE_SIZE}}));
    assert(work->save() == EditCommitResult::Committed); work.reset();
    auto saved = CelWorkspaceSession::open(root, 1, 0); assert(saved);
    for (unsigned i = 0; i < 2; ++i) {
        std::vector<std::uint8_t> compressed, decoded(TILE_BYTE_SIZE);
        assert(saved->readTile(i, 0, compressed));
        assert(LZ4_decompress_safe(reinterpret_cast<const char*>(compressed.data()),
            reinterpret_cast<char*>(decoded.data()), static_cast<int>(compressed.size()), TILE_BYTE_SIZE) == TILE_BYTE_SIZE);
        assert(std::memcmp(decoded.data(), bytes + i * TILE_BYTE_SIZE, TILE_BYTE_SIZE) == 0);
    }
    saved.reset(); std::filesystem::remove_all(root);
}
static void testStorageToGpu(VkPhysicalDevice physical, VkDevice device, std::uint32_t family,
    VkQueue queue, VkCommandPool pool, const std::uint8_t* raw) {
    char temp[] = "/tmp/kravation-storage-vulkan-XXXXXX"; assert(mkdtemp(temp));
    std::filesystem::path root(temp);
    ProjectIndex index; index.width = 256; index.height = 256; index.settings = {4, 24, 1};
    index.tracks = {{1, "Ink", {}}};
    assert(commitCelProject(root, index) == CommitResult::Committed);
    auto first = encodeTile(raw), second = encodeTile(raw + TILE_BYTE_SIZE);
    auto editor = CelEditSession::open(root);
    assert(editor && editor->createCel(10) && editor->createCel(11));
    assert(editor->setTile(10, 0, 0, 1, first) && editor->setTile(11, 0, 0, 2, second));
    assert(editor->setExposure(1, 0, 1, 10) && editor->setExposure(1, 1, 1, 11));
    assert(editor->commit() == EditCommitResult::Committed); editor.reset();
    auto workspace = CelWorkspaceSession::open(root, 1, 0); assert(workspace);
    TestPublisher publisher; std::mutex queueMutex; std::atomic_bool cancelled{false};
    auto change = [&](Frame frame, VkDeviceSize budget) {
        SwitchResult result = SwitchResult::Closed;
        std::thread worker([&] {
            CelVulkanTileSink sink(physical, device, family, queue, queueMutex, budget, publisher, &cancelled);
            result = workspace->switchWithPreparedTiles(1, frame, sink);
        });
        worker.join(); return result;
    };
    constexpr VkDeviceSize budget = 64u * 1024u * 1024u;
    assert(change(0, budget) == SwitchResult::Switched && publisher.info.cel == 10 && publisher.visible.size() == 1);
    verifyImage(physical, device, queue, pool, publisher.visible.tiles()[0].image, raw);
    assert(change(1, 0) == SwitchResult::RendererFailed && workspace->frame() == 0 && publisher.info.cel == 10);
    cancelled = true;
    assert(change(1, budget) == SwitchResult::RendererFailed && workspace->frame() == 0 && publisher.info.cel == 10);
    cancelled = false;
    assert(workspace->setTile(0, 0, 3, second));
    publisher.reject = true;
    assert(change(1, budget) == SwitchResult::RendererFailed);
    assert(workspace->frame() == 0 && !workspace->dirty() && publisher.info.cel == 10);
    auto saved = CelEditSession::open(root); std::vector<std::uint8_t> disk;
    assert(saved && saved->readTile(10, 0, 0, disk) && disk == second); saved.reset();
    verifyImage(physical, device, queue, pool, publisher.visible.tiles()[0].image, raw);
    publisher.reject = false;
    assert(change(1, budget) == SwitchResult::Switched && publisher.info.cel == 11 && workspace->frame() == 1);
    assert(!publisher.retired.vacant()); publisher.retired.reset(); // earlier readback has completed
    verifyImage(physical, device, queue, pool, publisher.visible.tiles()[0].image, raw + TILE_BYTE_SIZE);
    { std::ofstream file(root / "animation/blobs/3.lz4", std::ios::binary | std::ios::trunc); file << "bad"; }
    assert(change(0, budget) == SwitchResult::InvalidTarget && workspace->frame() == 1 && publisher.info.cel == 11);
    std::filesystem::remove(root / "animation/blobs/3.lz4"); assert(putCelBlob(root, 3, second));
    assert(change(0, budget) == SwitchResult::Switched && publisher.info.cel == 10);
    publisher.retired.reset();
    verifyImage(physical, device, queue, pool, publisher.visible.tiles()[0].image, raw + TILE_BYTE_SIZE);
    assert(change(2, budget) == SwitchResult::Switched && publisher.info.cel == kBlankCel && publisher.visible.size() == 0);
    publisher.retired.reset(); publisher.visible.reset(); workspace.reset();
    std::filesystem::remove_all(root);
}

// Exercise the actual publication/serial retirement owner with the software
// Vulkan driver. The test waits for each reader before certifying completion.
static void testPublication(VkPhysicalDevice physical, VkDevice device, std::uint32_t family,
    VkQueue queue, VkCommandPool pool, const std::uint8_t* raw) {
    CelVulkanPublication publication;
    std::mutex queueMutex;
    CelUploadInfo info{1, 0, 20, 256, 256, 1};
    auto install = [&](const std::uint8_t* bytes) {
        CelVulkanTileSink sink(physical, device, family, queue, queueMutex, 64u * 1024u * 1024u, publication);
        return sink.begin(info) && sink.stage(0, 0, bytes, TILE_BYTE_SIZE) && sink.publish();
    };
    assert(install(raw));
    {
        auto use = publication.lockForRecording();
        const auto* images = use.images(); assert(images && images->find(0, 0) && use.info().cel == 20);
        verifyImage(physical, device, queue, pool, images->find(0, 0)->image, raw);
        assert(use.submitted(1));
    }
    info.frame = 1; info.cel = 21; assert(install(raw + TILE_BYTE_SIZE));
    assert(publication.collectCompleted(0)); // the first serial is not yet certified
    {
        auto use = publication.lockForRecording();
        const auto* images = use.images(); assert(images && use.info().cel == 21);
        verifyImage(physical, device, queue, pool, images->find(0, 0)->image, raw + TILE_BYTE_SIZE);
        assert(use.submitted(2));
    }
    assert(publication.collectCompleted(1) && publication.collectCompleted(2));
    publication.shutdownAfterQueueIdle(); // all submitted work above has completed
}

// Reserve a non-tile-aligned blank cel and verify every private GPU tile.
static void testBlankCelTiles(VkPhysicalDevice physical, VkDevice device, std::uint32_t family,
    VkQueue queue, VkCommandPool pool) {
    char temp[] = "/tmp/kravation-blank-cel-XXXXXX"; assert(mkdtemp(temp));
    std::filesystem::path root(temp);
    ProjectIndex index; index.width = 513; index.height = 257; index.settings = {2, 24, 1};
    index.tracks = {{1, "Ink", {}}}; assert(commitCelProject(root, index) == CommitResult::Committed);
    auto editor = CelEditSession::open(root);
    assert(editor && editor->createCel(10) && editor->setExposure(1, 0, 1, 10));
    assert(editor->commit() == EditCommitResult::Committed); editor.reset();
    auto workspace = CelGpuWorkspace::open(root, 1, 0); assert(workspace);
    CelVulkanPublication publication; std::mutex mutex;
    assert(publishBlankCelTiles(*workspace, publication, physical, device, family, queue, mutex, 64u * 1024u * 1024u)
        == CelBlankResult::Published);
    std::vector<std::uint8_t> zeros(TILE_BYTE_SIZE, 0);
    {
        auto use = publication.lockForRecording();
        auto* tiles = use.images(); assert(tiles && tiles->size() == 6);
        for (std::uint32_t y = 0; y < 2; ++y) for (std::uint32_t x = 0; x < 3; ++x) {
            const auto* tile = tiles->find(x, y); assert(tile);
            verifyImage(physical, device, queue, pool, tile->image, zeros.data());
        }
        assert(use.submitted(1)); // verifyImage completed each submission
    }
    assert(publication.collectCompleted(1) && publication.shutdownAfterQueueIdle());
    workspace.reset();
    std::vector<std::uint8_t> painted(TILE_BYTE_SIZE, 0);
    for (std::size_t i = 0; i < painted.size(); i += 8) { painted[i + 1] = 0x38; painted[i + 7] = 0x38; }
    editor = CelEditSession::open(root); assert(editor);
    assert(editor->setTile(10, 1, 0, 120, encodeTile(painted.data())));
    assert(editor->commit() == EditCommitResult::Committed); editor.reset();
    workspace = CelGpuWorkspace::open(root, 1, 0); assert(workspace);
    CelVulkanPublication restored;
    assert(publishSavedCelTiles(*workspace, restored, physical, device, family, queue, mutex, 64u * 1024u * 1024u)
        == CelBlankResult::Published);
    {
        auto use = restored.lockForRecording(); const auto* tiles = use.images(); assert(tiles && tiles->size() == 6);
        for (std::uint32_t y = 0; y < 2; ++y) for (std::uint32_t x = 0; x < 3; ++x) {
            const auto* tile = tiles->find(x, y); assert(tile);
            verifyImage(physical, device, queue, pool, tile->image, x == 1 && y == 0 ? painted.data() : zeros.data());
        }
        assert(use.submitted(1));
    }
    assert(restored.shutdownAfterQueueIdle());
    workspace.reset(); std::filesystem::remove_all(root);
}

// Exercise the production fallback compositor shader against an uploaded cel
// view. The output is checked in linear premultiplied RGBA16F, offscreen.
static void testComposite(VkPhysicalDevice physical, VkDevice device, std::uint32_t family,
    VkQueue queue, VkCommandPool pool, const char* shaderPath) {
    std::vector<std::uint8_t> pixels(TILE_BYTE_SIZE, 0);
    for (std::size_t i = 0; i < pixels.size(); i += 8) { pixels[i + 1] = 0x38; pixels[i + 7] = 0x38; } // (0.5,0,0,0.5)
    std::vector<std::uint8_t> green(TILE_BYTE_SIZE, 0);
    for (std::size_t i = 0; i < green.size(); i += 8) { green[i + 3] = 0x38; green[i + 7] = 0x38; }
    CelVulkanUploadBatch batch; CelVulkanImageSet cel;
    assert(batch.initialize(physical, device, family, 512, 256, 2, 64u * 1024u * 1024u) == VK_SUCCESS);
    assert(batch.stage(0, 0, pixels.data(), pixels.size()) && batch.stage(1, 0, green.data(), green.size()) && batch.submit(queue) == VK_SUCCESS);
    assert(batch.wait(UINT64_MAX) == VK_SUCCESS && batch.take(cel));
    assert(cel.find(0, 0) && cel.find(1, 0) && !cel.find(2, 0));
    CelVulkanPublication publication;
    const CelUploadInfo info{1, 0, 10, 512, 256, 2};
    assert(publication.install(info, cel));
    Image accum = makeImage(physical, device), clip = makeImage(physical, device);
    Image accum2 = makeImage(physical, device), clip2 = makeImage(physical, device);
    constexpr std::uint32_t canvasW = 259, canvasH = 258;
    Image canvas = makeImage(physical, device, canvasW, canvasH);
    auto createView = [&](VkImage image) {
        VkImageViewCreateInfo ci{}; ci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ci.image = image; ci.viewType = VK_IMAGE_VIEW_TYPE_2D; ci.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        ci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageView view{}; assert(vkCreateImageView(device, &ci, nullptr, &view) == VK_SUCCESS); return view;
    };
    VkImageView accumView = createView(accum.image), clipView = createView(clip.image);
    VkImageView accumView2 = createView(accum2.image), clipView2 = createView(clip2.image);
    VkSamplerCreateInfo si{}; si.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    si.magFilter = VK_FILTER_NEAREST; si.minFilter = VK_FILTER_NEAREST; si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VkSampler sampler{}; assert(vkCreateSampler(device, &si, nullptr, &sampler) == VK_SUCCESS);
    VkDescriptorSetLayoutBinding bindings[] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {3, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    };
    VkDescriptorSetLayoutCreateInfo li{}; li.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    li.bindingCount = 4; li.pBindings = bindings;
    VkDescriptorSetLayout layout{}; assert(vkCreateDescriptorSetLayout(device, &li, nullptr, &layout) == VK_SUCCESS);
    VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(FallbackCompositePush)};
    VkPipelineLayoutCreateInfo pli{}; pli.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pli.setLayoutCount = 1; pli.pSetLayouts = &layout; pli.pushConstantRangeCount = 1; pli.pPushConstantRanges = &range;
    VkPipelineLayout pipelineLayout{}; assert(vkCreatePipelineLayout(device, &pli, nullptr, &pipelineLayout) == VK_SUCCESS);
    std::ifstream file(shaderPath, std::ios::binary | std::ios::ate); assert(file);
    const auto size = file.tellg(); assert(size > 0 && size % 4 == 0);
    std::vector<std::uint32_t> words(static_cast<std::size_t>(size) / 4);
    file.seekg(0); assert(file.read(reinterpret_cast<char*>(words.data()), size));
    VkShaderModuleCreateInfo mi{}; mi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    mi.codeSize = words.size() * 4; mi.pCode = words.data();
    VkShaderModule module{}; assert(vkCreateShaderModule(device, &mi, nullptr, &module) == VK_SUCCESS);
    VkComputePipelineCreateInfo pi{}; pi.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    pi.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO; pi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pi.stage.module = module; pi.stage.pName = "main"; pi.layout = pipelineLayout;
    VkPipeline pipeline{}; assert(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pi, nullptr, &pipeline) == VK_SUCCESS);
    vkDestroyShaderModule(device, module, nullptr);
    VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 4}};
    VkDescriptorPoolCreateInfo dpi{}; dpi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpi.maxSets = 2; dpi.poolSizeCount = 2; dpi.pPoolSizes = sizes;
    VkDescriptorPool descriptors{}; assert(vkCreateDescriptorPool(device, &dpi, nullptr, &descriptors) == VK_SUCCESS);
    VkDescriptorSetAllocateInfo dai{}; dai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    VkDescriptorSetLayout layouts[] = {layout, layout};
    dai.descriptorPool = descriptors; dai.descriptorSetCount = 2; dai.pSetLayouts = layouts;
    VkDescriptorSet sets[2]{}; assert(vkAllocateDescriptorSets(device, &dai, sets) == VK_SUCCESS);
    Buffer output = makeHostBuffer(physical, device, VK_BUFFER_USAGE_TRANSFER_DST_BIT, canvasW * canvasH * 8u);
    VkCommandBufferAllocateInfo cai{}; cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cai.commandPool = pool; cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cai.commandBufferCount = 1;
    VkCommandBuffer cmd{}; assert(vkAllocateCommandBuffers(device, &cai, &cmd) == VK_SUCCESS);
    VkCommandBufferBeginInfo begin{}; begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT; assert(vkBeginCommandBuffer(cmd, &begin) == VK_SUCCESS);
    VkImageMemoryBarrier clearBarriers[4]{};
    VkImage images[] = {accum.image, clip.image, accum2.image, clip2.image};
    for (int i = 0; i < 4; ++i) {
        auto& b = clearBarriers[i]; b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = images[i]; b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    }
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 4, clearBarriers);
    VkClearColorValue zero{}; VkImageSubresourceRange imageRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    for (auto image : images) vkCmdClearColorImage(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &imageRange);
    for (auto& b : clearBarriers) {
        b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    }
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 4, clearBarriers);
    const CelPublishedComposite::Tile compositeTiles[] = {
        {0, 0, sets[0], accumView, clipView}, {1, 0, sets[1], accumView2, clipView2},
    };
    auto composite = CelPublishedComposite::recordTiles(publication, info, compositeTiles, device, cmd, pipeline, pipelineLayout,
        sampler, 0.5f);
    assert(composite);
    VkImageMemoryBarrier toCopy[3]{};
    toCopy[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    toCopy[0].srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT; toCopy[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    toCopy[0].oldLayout = VK_IMAGE_LAYOUT_GENERAL; toCopy[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    toCopy[0].srcQueueFamilyIndex = toCopy[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toCopy[0].image = accum.image; toCopy[0].subresourceRange = imageRange;
    toCopy[1].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    toCopy[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; toCopy[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toCopy[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toCopy[1].srcQueueFamilyIndex = toCopy[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toCopy[1].image = canvas.image; toCopy[1].subresourceRange = imageRange;
    toCopy[2] = toCopy[0]; toCopy[2].image = accum2.image;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 3, toCopy);
    vkCmdClearColorImage(cmd, canvas.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &imageRange);
    VkMemoryBarrier writeBarrier{}; writeBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    writeBarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; writeBarrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &writeBarrier, 0, nullptr, 0, nullptr);
    assert(recordCompositeTileCopy(cmd, accum.image, canvas.image, canvasW, canvasH, 0, 0));
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &writeBarrier, 0, nullptr, 0, nullptr);
    assert(recordCompositeTileCopy(cmd, accum2.image, canvas.image, canvasW, canvasH, 1, 0));
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &writeBarrier, 0, nullptr, 0, nullptr);
    // Exercise the 3x2 corner clipping separately from the two source coordinates.
    assert(recordCompositeTileCopy(cmd, accum2.image, canvas.image, canvasW, canvasH, 1, 1));
    assert(!recordCompositeTileCopy(cmd, accum.image, canvas.image, canvasW, canvasH, 2, 0));
    VkImageMemoryBarrier read{}; read.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    read.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; read.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    read.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; read.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    read.srcQueueFamilyIndex = read.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    read.image = canvas.image; read.subresourceRange = imageRange;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &read);
    VkBufferImageCopy copy{}; copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; copy.imageExtent = {canvasW, canvasH, 1};
    vkCmdCopyImageToBuffer(cmd, canvas.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, output.buffer, 1, &copy);
    VkBufferMemoryBarrier host{}; host.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    host.srcQueueFamilyIndex = host.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; host.buffer = output.buffer; host.size = VK_WHOLE_SIZE;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &host, 0, nullptr);
    assert(vkEndCommandBuffer(cmd) == VK_SUCCESS);
    VkFenceCreateInfo fi{}; fi.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence fence{}; assert(vkCreateFence(device, &fi, nullptr, &fence) == VK_SUCCESS);
    VkSubmitInfo submit{}; submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO; submit.commandBufferCount = 1; submit.pCommandBuffers = &cmd;
    assert(vkQueueSubmit(queue, 1, &submit, fence) == VK_SUCCESS);
    assert(composite->completeSubmission(true, 1)); composite.reset();
    assert(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX) == VK_SUCCESS);
    auto* result = static_cast<const std::uint8_t*>(output.mapped);
    for (std::uint32_t y = 0; y < canvasH; ++y) for (std::uint32_t x = 0; x < canvasW; ++x) {
        const auto i = (static_cast<std::size_t>(y) * canvasW + x) * 8;
        const bool red = x < 256 && y < 256;
        const bool isGreen = x >= 256;
        assert(result[i] == 0 && result[i + 1] == (red ? 0x34 : 0) && result[i + 2] == 0 &&
            result[i + 3] == (isGreen ? 0x34 : 0) && result[i + 4] == 0 && result[i + 5] == 0 &&
            result[i + 6] == 0 && result[i + 7] == ((red || isGreen) ? 0x34 : 0));
    }
    vkDestroyFence(device, fence, nullptr); vkFreeCommandBuffers(device, pool, 1, &cmd);
    vkUnmapMemory(device, output.memory); vkDestroyBuffer(device, output.buffer, nullptr); vkFreeMemory(device, output.memory, nullptr);
    vkDestroyDescriptorPool(device, descriptors, nullptr); vkDestroyPipeline(device, pipeline, nullptr);
    vkDestroyPipelineLayout(device, pipelineLayout, nullptr); vkDestroyDescriptorSetLayout(device, layout, nullptr);
    vkDestroySampler(device, sampler, nullptr); vkDestroyImageView(device, accumView, nullptr); vkDestroyImageView(device, clipView, nullptr);
    vkDestroyImageView(device, accumView2, nullptr); vkDestroyImageView(device, clipView2, nullptr);
    vkDestroyImage(device, accum2.image, nullptr); vkFreeMemory(device, accum2.memory, nullptr);
    vkDestroyImage(device, clip2.image, nullptr); vkFreeMemory(device, clip2.memory, nullptr);
    vkDestroyImage(device, accum.image, nullptr); vkFreeMemory(device, accum.memory, nullptr);
    vkDestroyImage(device, clip.image, nullptr); vkFreeMemory(device, clip.memory, nullptr);
    vkDestroyImage(device, canvas.image, nullptr); vkFreeMemory(device, canvas.memory, nullptr);
    assert(publication.collectCompleted(1) && publication.shutdownAfterQueueIdle());
    cel.reset(); // all consumers have completed
}

// Exercise the same mutex from renderer-style and cel-style submitters with
// real Vulkan validation enabled. Fence waits happen outside the queue lock.
static void testSharedQueue(VkDevice device, VkQueue queue) {
    VulkanQueueSync sync;
    std::atomic_bool ok{true};
    auto worker = [&](bool renderer) {
        for (int i = 0; i < 40; ++i) {
            VkFenceCreateInfo fi{}; fi.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
            VkFence fence{};
            if (vkCreateFence(device, &fi, nullptr, &fence) != VK_SUCCESS) { ok = false; return; }
            VkSubmitInfo info{}; info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            VkResult result;
            if (renderer) result = sync.submit(queue, 1, &info, fence);
            else { std::lock_guard<std::mutex> lock(sync.mutex()); result = vkQueueSubmit(queue, 1, &info, fence); }
            if (result != VK_SUCCESS) { ok = false; vkDestroyFence(device, fence, nullptr); return; }
            result = vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX);
            if (result != VK_SUCCESS) { ok = false; return; } // don't destroy potentially in-use fence
            vkDestroyFence(device, fence, nullptr);
        }
    };
    std::thread first(worker, true), second(worker, false);
    first.join(); second.join(); assert(ok.load());
    assert(sync.waitDeviceIdle(device) == VK_SUCCESS);
}

// Offscreen multi-tile save/reopen: synthetic full-canvas stroke crosses the
// 256-pixel boundary and reaches the one-pixel-wide right-edge tile. No GLES,
// stylus input, Android lifecycle, or real project is involved.
static void testMultiTileStrokeSaveReopen(VkPhysicalDevice physical, VkDevice device, std::uint32_t family,
    VkQueue queue, VkCommandPool pool, VkPipeline pipeline, VkPipelineLayout pipelineLayout,
    VkSampler sampler, const VkDescriptorSet (&sets)[3]) {
    constexpr std::uint32_t width = 513, height = 257;
    constexpr VkDeviceSize budget = 64u * 1024u * 1024u;
    char temp[] = "/tmp/kravation-multistroke-XXXXXX"; assert(mkdtemp(temp));
    std::filesystem::path root(temp);
    ProjectIndex index; index.width = width; index.height = height; index.settings = {4, 24, 1};
    index.tracks = {{1, "Ink", {}}}; assert(commitCelProject(root, index) == CommitResult::Committed);
    auto edit = CelEditSession::open(root);
    assert(edit && edit->createCel(10) && edit->createCel(11) && edit->createCel(12));
    assert(edit->setExposure(1, 0, 1, 10) && edit->setExposure(1, 1, 1, 11) && edit->setExposure(1, 2, 1, 12));
    std::vector<std::uint8_t> destination(TILE_BYTE_SIZE, 0);
    destination[5] = destination[7] = 0x38; // blue at tile (1,0), pixel (0,0)
    assert(edit->setTile(11, 1, 0, 600, encodeTile(destination.data())));
    assert(edit->commit() == EditCommitResult::Committed); edit.reset();
    auto workspace = CelGpuWorkspace::open(root, 1, 0); assert(workspace);
    std::mutex queueMutex;
    CelVulkanPublication publication;
    assert(publishBlankCelTiles(*workspace, publication, physical, device, family, queue, queueMutex, budget)
        == CelBlankResult::Published);

    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 8u, 0);
    std::vector<std::uint8_t> expected[3];
    for (auto& tile : expected) tile.resize(TILE_BYTE_SIZE);
    std::vector<std::uint8_t> blank(TILE_BYTE_SIZE, 0);
    for (std::uint32_t y = 3; y < 10; ++y) {
        for (std::uint32_t x = 250; x <= 262; ++x) {
            const auto src = (static_cast<std::size_t>(y) * width + x) * 8;
            const auto dest = (static_cast<std::size_t>(y) * TILE_SIZE + (x % TILE_SIZE)) * 8;
            pixels[src + 1] = pixels[src + 7] = 0x38;
            expected[x / TILE_SIZE][dest + 1] = expected[x / TILE_SIZE][dest + 7] = 0x38;
        }
        const auto src = (static_cast<std::size_t>(y) * width + 512) * 8;
        const auto dest = static_cast<std::size_t>(y) * TILE_SIZE * 8;
        pixels[src + 3] = pixels[src + 7] = 0x38;
        expected[2][dest + 3] = expected[2][dest + 7] = 0x38;
    }
    Image stroke = makeImage(physical, device, width, height);
    VkImageViewCreateInfo vi{}; vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image = stroke.image; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView strokeView{}; assert(vkCreateImageView(device, &vi, nullptr, &strokeView) == VK_SUCCESS);
    Buffer upload = makeHostBuffer(physical, device, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, pixels.size());
    std::memcpy(upload.mapped, pixels.data(), pixels.size());
    VkCommandBufferAllocateInfo cai{}; cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cai.commandPool = pool; cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cai.commandBufferCount = 1;
    VkCommandBuffer cmd{}; assert(vkAllocateCommandBuffers(device, &cai, &cmd) == VK_SUCCESS);
    VkCommandBufferBeginInfo begin{}; begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT; assert(vkBeginCommandBuffer(cmd, &begin) == VK_SUCCESS);
    VkImageMemoryBarrier barrier{}; barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = stroke.image; barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0, nullptr, 0, nullptr, 1, &barrier);
    VkBufferImageCopy copy{}; copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {width, height, 1};
    vkCmdCopyBufferToImage(cmd, upload.buffer, stroke.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        0, 0, nullptr, 0, nullptr, 1, &barrier);
    CelStrokeTile targets[] = {{{0, 0}, sets[0]}, {{1, 0}, sets[1]}, {{2, 0}, sets[2]}};
    auto recording = CelPublishedStroke::record(*workspace, publication, device, cmd, pipeline, pipelineLayout,
        strokeView, sampler, VK_IMAGE_LAYOUT_GENERAL, {}, targets, 3);
    assert(recording && workspace->save() == GpuSaveResult::WritePending);
    assert(vkEndCommandBuffer(cmd) == VK_SUCCESS);
    VkFenceCreateInfo fi{}; fi.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence fence{}; assert(vkCreateFence(device, &fi, nullptr, &fence) == VK_SUCCESS);
    VkSubmitInfo submit{}; submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1; submit.pCommandBuffers = &cmd;
    assert(vkQueueSubmit(queue, 1, &submit, fence) == VK_SUCCESS);
    assert(recording->completeSubmission(true, 1)); recording.reset();
    assert(workspace->save() == GpuSaveResult::GpuDirty);
    assert(switchWithWritableCelTiles(*workspace, publication, 1, 1, physical, device, family, queue, queueMutex, budget)
        == SwitchResult::GpuDirty);
    assert(workspace->frame() == 0);
    assert(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX) == VK_SUCCESS);
    CelPublishedStageTile tiles[] = {{{2, 0}, 503}, {{0, 0}, 501}, {{1, 0}, 502}};
    assert(stagePublishedCelDirtyTiles(*workspace, publication, physical, device, family, queue, queueMutex, tiles, 2, budget)
        == CelVulkanStageResult::InvalidSources);
    assert(workspace->save() == GpuSaveResult::GpuDirty && !workspace->readbackPending());
    // A collision in one tile must not allow any part of the batch to save.
    assert(putCelBlob(root, 502, encodeTile(blank.data())));
    assert(stagePublishedCelDirtyTiles(*workspace, publication, physical, device, family, queue, queueMutex, tiles, 3, budget)
        == CelVulkanStageResult::StagingFailure);
    assert(workspace->save() == GpuSaveResult::GpuDirty && !workspace->readbackPending());
    tiles[2].blob = 504;
    assert(stagePublishedCelDirtyTiles(*workspace, publication, physical, device, family, queue, queueMutex, tiles, 3, budget)
        == CelVulkanStageResult::Staged);
    assert(workspace->workspaceDirty());
    assert(switchWithWritableCelTiles(*workspace, publication, 1, 1, physical, device, family, queue, queueMutex, 0)
        == SwitchResult::RendererFailed);
    assert(workspace->frame() == 0 && workspace->workspaceDirty());
    assert(switchWithWritableCelTiles(*workspace, publication, 1, 1, physical, device, family, queue, queueMutex, budget)
        == SwitchResult::Switched);
    assert(workspace->frame() == 1 && !workspace->workspaceDirty() && publication.collectCompleted(1));
    {
        auto use = publication.lockForRecording(); const auto* images = use.images();
        assert(images && images->size() == 6 && use.info().cel == 11);
        for (std::uint32_t y = 0; y < 2; ++y) for (std::uint32_t x = 0; x < 3; ++x) {
            const auto* tile = images->find(x, y); assert(tile);
            verifyImage(physical, device, queue, pool, tile->image, x == 1 && y == 0 ? destination.data() : blank.data());
        }
        assert(use.submitted(2));
    }
    assert(switchWithWritableCelTiles(*workspace, publication, 1, 2, physical, device, family, queue, queueMutex, budget)
        == SwitchResult::Switched);
    assert(workspace->frame() == 2 && publication.collectCompleted(2));
    {
        auto use = publication.lockForRecording(); const auto* images = use.images();
        assert(images && images->size() == 6 && use.info().cel == 12);
        for (std::uint32_t y = 0; y < 2; ++y) for (std::uint32_t x = 0; x < 3; ++x) {
            const auto* tile = images->find(x, y); assert(tile);
            verifyImage(physical, device, queue, pool, tile->image, blank.data());
        }
        assert(use.submitted(3));
    }
    assert(switchWithWritableCelTiles(*workspace, publication, 1, 3, physical, device, family, queue, queueMutex, budget)
        == SwitchResult::RendererFailed);
    assert(workspace->frame() == 2 && publication.collectCompleted(3));
    assert(publication.shutdownAfterQueueIdle()); workspace.reset();
    auto reopened = CelGpuWorkspace::open(root, 1, 0); assert(reopened);
    CelVulkanPublication restored;
    assert(publishSavedCelTiles(*reopened, restored, physical, device, family, queue, queueMutex, budget)
        == CelBlankResult::Published);
    {
        auto use = restored.lockForRecording(); const auto* images = use.images(); assert(images && images->size() == 6);
        for (std::uint32_t y = 0; y < 2; ++y) for (std::uint32_t x = 0; x < 3; ++x) {
            const auto* tile = images->find(x, y); assert(tile);
            verifyImage(physical, device, queue, pool, tile->image, y == 0 ? expected[x].data() : blank.data());
        }
        assert(use.submitted(1)); // each readback above has waited for completion
    }
    assert(restored.shutdownAfterQueueIdle()); reopened.reset();
    vkDestroyFence(device, fence, nullptr); vkFreeCommandBuffers(device, pool, 1, &cmd);
    vkUnmapMemory(device, upload.memory); vkDestroyBuffer(device, upload.buffer, nullptr); vkFreeMemory(device, upload.memory, nullptr);
    vkDestroyImageView(device, strokeView, nullptr); vkDestroyImage(device, stroke.image, nullptr); vkFreeMemory(device, stroke.memory, nullptr);
    std::filesystem::remove_all(root);
}

// Offscreen vertical slice using the production stroke-commit shader. The stroke
// image is synthesized here; GLES front-buffer and real input are not involved.
static void testStrokeSaveReopen(VkPhysicalDevice physical, VkDevice device, std::uint32_t family,
    VkQueue queue, VkCommandPool pool, const char* shaderPath) {
    char temp[] = "/tmp/kravation-stroke-cel-XXXXXX"; assert(mkdtemp(temp));
    std::filesystem::path root(temp);
    ProjectIndex index; index.width = 256; index.height = 256; index.settings = {2, 24, 1};
    index.tracks = {{1, "Ink", {}}}; assert(commitCelProject(root, index) == CommitResult::Committed);
    auto editor = CelEditSession::open(root);
    assert(editor && editor->createCel(10) && editor->setExposure(1, 0, 1, 10));
    assert(editor->commit() == EditCommitResult::Committed); editor.reset();
    auto work = CelGpuWorkspace::open(root, 1, 0); assert(work);

    std::vector<std::uint8_t> blank(TILE_BYTE_SIZE), stroke(TILE_BYTE_SIZE);
    // 0.5 red, 0.5 alpha, premultiplied half-float rectangle.
    for (std::size_t y = 48; y < 176; ++y) for (std::size_t x = 32; x < 200; ++x) {
        auto at = (y * 256 + x) * 8; stroke[at + 1] = 0x38; stroke[at + 7] = 0x38;
    }
    CelVulkanUploadBatch strokeBatch; CelVulkanImageSet strokeImage;
    constexpr VkDeviceSize budget = 64u * 1024u * 1024u;
    std::mutex queueMutex;
    CelVulkanPublication publication;
    assert(publishBlankCelTiles(*work, publication, physical, device, family, queue, queueMutex, budget) == CelBlankResult::Published);
    assert(publishBlankCelTiles(*work, publication, physical, device, family, queue, queueMutex, budget) == CelBlankResult::NotReady);
    assert(strokeBatch.initialize(physical, device, family, 256, 256, 1, budget) == VK_SUCCESS);
    assert(strokeBatch.stage(0, 0, stroke.data(), stroke.size()) && strokeBatch.submit(queue) == VK_SUCCESS);
    assert(strokeBatch.wait(UINT64_MAX) == VK_SUCCESS && strokeBatch.take(strokeImage));

    VkSamplerCreateInfo si{}; si.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    si.magFilter = si.minFilter = VK_FILTER_NEAREST; si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VkSampler sampler{}; assert(vkCreateSampler(device, &si, nullptr, &sampler) == VK_SUCCESS);
    VkDescriptorSetLayoutBinding bindings[] = {
        {0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo li{}; li.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    li.bindingCount = 2; li.pBindings = bindings;
    VkDescriptorSetLayout layout{}; assert(vkCreateDescriptorSetLayout(device, &li, nullptr, &layout) == VK_SUCCESS);
    VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(StrokeCommitPush)};
    VkPipelineLayoutCreateInfo pli{}; pli.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pli.setLayoutCount = 1; pli.pSetLayouts = &layout; pli.pushConstantRangeCount = 1; pli.pPushConstantRanges = &range;
    VkPipelineLayout pipelineLayout{}; assert(vkCreatePipelineLayout(device, &pli, nullptr, &pipelineLayout) == VK_SUCCESS);
    std::ifstream file(shaderPath, std::ios::binary | std::ios::ate); assert(file);
    auto size = file.tellg(); assert(size > 0 && size % 4 == 0);
    std::vector<std::uint32_t> words(static_cast<std::size_t>(size) / 4);
    file.seekg(0); assert(file.read(reinterpret_cast<char*>(words.data()), size));
    VkShaderModuleCreateInfo mi{}; mi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    mi.codeSize = words.size() * 4; mi.pCode = words.data();
    VkShaderModule module{}; assert(vkCreateShaderModule(device, &mi, nullptr, &module) == VK_SUCCESS);
    VkComputePipelineCreateInfo pi{}; pi.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    pi.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO; pi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pi.stage.module = module; pi.stage.pName = "main"; pi.layout = pipelineLayout;
    VkPipeline pipeline{}; assert(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pi, nullptr, &pipeline) == VK_SUCCESS);
    vkDestroyShaderModule(device, module, nullptr);
    VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 3}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3}};
    VkDescriptorPoolCreateInfo dpi{}; dpi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpi.maxSets = 3; dpi.poolSizeCount = 2; dpi.pPoolSizes = sizes;
    VkDescriptorPool descriptors{}; assert(vkCreateDescriptorPool(device, &dpi, nullptr, &descriptors) == VK_SUCCESS);
    VkDescriptorSetAllocateInfo dai{}; dai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    VkDescriptorSetLayout layouts[] = {layout, layout, layout};
    dai.descriptorPool = descriptors; dai.descriptorSetCount = 3; dai.pSetLayouts = layouts;
    VkDescriptorSet sets[3]{}; assert(vkAllocateDescriptorSets(device, &dai, sets) == VK_SUCCESS);
    VkDescriptorSet set = sets[0];
    VkCommandBufferAllocateInfo cai{}; cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cai.commandPool = pool; cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cai.commandBufferCount = 1;
    VkCommandBuffer cmd{}; assert(vkAllocateCommandBuffers(device, &cai, &cmd) == VK_SUCCESS);
    VkCommandBufferBeginInfo begin{}; begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT; assert(vkBeginCommandBuffer(cmd, &begin) == VK_SUCCESS);
    CelStrokeTile target{{0, 0}, set};
    auto recording = CelPublishedStroke::record(*work, publication, device, cmd, pipeline, pipelineLayout,
        strokeImage.find(0, 0)->view, sampler, VK_IMAGE_LAYOUT_GENERAL, {}, &target, 1);
    assert(recording && work->save() == GpuSaveResult::WritePending);
    StrokeCommitPush push{0, 0, 256, 256, 0, 1.f, 0};
    // Exercise the same command path for alpha-locked paint and erasing. A
    // compute dependency is required between the three writes to this tile.
    VkMemoryBarrier between{}; between.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    between.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    between.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        0, 1, &between, 0, nullptr, 0, nullptr);
    push.alphaLock = 1;
    assert(recordStrokeCommit(cmd, pipeline, pipelineLayout, set, push));
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        0, 1, &between, 0, nullptr, 0, nullptr);
    push.alphaLock = 0; push.eraser = 1;
    assert(recordStrokeCommit(cmd, pipeline, pipelineLayout, set, push));
    assert(vkEndCommandBuffer(cmd) == VK_SUCCESS);
    VkFenceCreateInfo fi{}; fi.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence fence{}; assert(vkCreateFence(device, &fi, nullptr, &fence) == VK_SUCCESS);
    VkSubmitInfo submit{}; submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO; submit.commandBufferCount = 1; submit.pCommandBuffers = &cmd;
    assert(vkQueueSubmit(queue, 1, &submit, fence) == VK_SUCCESS);
    assert(recording->completeSubmission(true, 1));
    recording.reset();
    assert(work->save() == GpuSaveResult::GpuDirty);
    assert(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX) == VK_SUCCESS);
    auto expected = stroke;
    // 0.5 paint -> 0.625 with alpha lock -> 0.3125 after erasing.
    for (std::size_t i = 0; i < expected.size(); i += 8) {
        if (expected[i + 7]) { expected[i + 1] = 0x35; expected[i + 7] = 0x35; }
    }
    CelPublishedStageTile stageSource{{0, 0}, 123};
    auto invalidSource = stageSource; invalidSource.coord.x = 1;
    assert(stagePublishedCelDirtyTiles(*work, publication, physical, device, family, queue, queueMutex, &invalidSource, 1, budget)
        == CelVulkanStageResult::InvalidSources);
    auto badErase = stageSource; badErase.blob = 0;
    assert(stagePublishedCelDirtyTiles(*work, publication, physical, device, family, queue, queueMutex, &badErase, 1, budget)
        == CelVulkanStageResult::InvalidSources);
    assert(stagePublishedCelDirtyTiles(*work, publication, physical, VK_NULL_HANDLE, family, queue, queueMutex, &stageSource, 1, budget)
        == CelVulkanStageResult::NotReady);
    assert(work->gpuDirty() && !work->readbackPending() && !publication.unsafe());
    assert(stagePublishedCelDirtyTiles(*work, publication, physical, device, family, queue, queueMutex, &stageSource, 1, 0)
        == CelVulkanStageResult::ResourceFailure);
    assert(work->gpuDirty() && !work->readbackPending());
    // A disk ID collision leaves the GPU data dirty so a fresh ID can retry.
    assert(putCelBlob(root, 123, encodeTile(blank.data())));
    assert(stagePublishedCelDirtyTiles(*work, publication, physical, device, family, queue, queueMutex, &stageSource, 1, budget)
        == CelVulkanStageResult::StagingFailure);
    assert(work->gpuDirty() && !work->readbackPending() && !publication.unsafe());
    stageSource.blob = 124;
    assert(stagePublishedCelDirtyTiles(*work, publication, physical, device, family, queue, queueMutex, &stageSource, 1, budget)
        == CelVulkanStageResult::Staged);
    assert(work->save() == GpuSaveResult::Committed && !work->workspaceDirty());
    assert(publication.shutdownAfterQueueIdle());
    work.reset();
    // Reopen into a fresh GPU workspace, preserve the saved pixels and draw a
    // second stroke through the same guarded path before saving a second time.
    auto reopenedWork = CelGpuWorkspace::open(root, 1, 0); assert(reopenedWork);
    CelVulkanPublication reopenedPublication;
    assert(publishSavedCelTiles(*reopenedWork, reopenedPublication, physical, device, family, queue, queueMutex, budget)
        == CelBlankResult::Published);
    {
        auto use = reopenedPublication.lockForRecording();
        const auto* image = use.images()->find(0, 0); assert(image);
        verifyImage(physical, device, queue, pool, image->image, expected.data());
        assert(use.submitted(1)); // verifyImage waited for completion
    }
    VkCommandBuffer cmd2{}; assert(vkAllocateCommandBuffers(device, &cai, &cmd2) == VK_SUCCESS);
    assert(vkBeginCommandBuffer(cmd2, &begin) == VK_SUCCESS);
    auto second = CelPublishedStroke::record(*reopenedWork, reopenedPublication, device, cmd2, pipeline, pipelineLayout,
        strokeImage.find(0, 0)->view, sampler, VK_IMAGE_LAYOUT_GENERAL, {}, &target, 1);
    assert(second && vkEndCommandBuffer(cmd2) == VK_SUCCESS);
    VkFence fence2{}; assert(vkCreateFence(device, &fi, nullptr, &fence2) == VK_SUCCESS);
    VkSubmitInfo submit2 = submit; submit2.pCommandBuffers = &cmd2;
    assert(vkQueueSubmit(queue, 1, &submit2, fence2) == VK_SUCCESS);
    assert(second->completeSubmission(true, 2)); second.reset();
    assert(vkWaitForFences(device, 1, &fence2, VK_TRUE, UINT64_MAX) == VK_SUCCESS);
    CelPublishedStageTile secondStage{{0, 0}, 125};
    assert(stagePublishedCelDirtyTiles(*reopenedWork, reopenedPublication, physical, device, family, queue,
        queueMutex, &secondStage, 1, budget) == CelVulkanStageResult::Staged);
    assert(reopenedWork->save() == GpuSaveResult::Committed);
    // 0.3125 + 0.5 * (1 - 0.3125) = 0.65625 (half 0x3940).
    for (std::size_t i = 0; i < expected.size(); i += 8) {
        if (expected[i + 7]) { expected[i] = 0x40; expected[i + 1] = 0x39; expected[i + 6] = 0x40; expected[i + 7] = 0x39; }
    }
    assert(reopenedPublication.shutdownAfterQueueIdle()); reopenedWork.reset(); strokeImage.reset();
    auto reopened = CelWorkspaceSession::open(root, 1, 0); assert(reopened);
    TestPublisher publisher; std::mutex mutex;
    CelVulkanTileSink sink(physical, device, family, queue, mutex, budget, publisher);
    assert(reopened->switchWithPreparedTiles(1, 0, sink) == SwitchResult::Switched);
    assert(publisher.info.cel == 10 && publisher.visible.size() == 1);
    verifyImage(physical, device, queue, pool, publisher.visible.tiles()[0].image, expected.data());
    publisher.visible.reset(); reopened.reset();
    testMultiTileStrokeSaveReopen(physical, device, family, queue, pool, pipeline, pipelineLayout, sampler, sets);
    vkDestroyFence(device, fence2, nullptr); vkFreeCommandBuffers(device, pool, 1, &cmd2);
    vkDestroyFence(device, fence, nullptr); vkFreeCommandBuffers(device, pool, 1, &cmd);
    vkDestroyDescriptorPool(device, descriptors, nullptr); vkDestroyPipeline(device, pipeline, nullptr);
    vkDestroyPipelineLayout(device, pipelineLayout, nullptr); vkDestroyDescriptorSetLayout(device, layout, nullptr);
    vkDestroySampler(device, sampler, nullptr);
    std::filesystem::remove_all(root);
}

int main(int argc, char** argv) {
    assert(argc == 3);
    const char* layer = "VK_LAYER_KHRONOS_validation";
    const char* extension = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    VkApplicationInfo application{}; application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    application.pApplicationName = "Kravation cel upload test"; application.apiVersion = VK_API_VERSION_1_1;
    VkDebugUtilsMessengerCreateInfoEXT debug{}; debug.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    debug.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    debug.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
        VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    debug.pfnUserCallback = diagnostic;
    VkInstanceCreateInfo instanceInfo{}; instanceInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    instanceInfo.pNext = &debug; instanceInfo.pApplicationInfo = &application;
    instanceInfo.enabledLayerCount = 1; instanceInfo.ppEnabledLayerNames = &layer;
    instanceInfo.enabledExtensionCount = 1; instanceInfo.ppEnabledExtensionNames = &extension;
    VkInstance instance{}; assert(vkCreateInstance(&instanceInfo, nullptr, &instance) == VK_SUCCESS);
    auto createMessenger = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"));
    auto destroyMessenger = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"));
    assert(createMessenger && destroyMessenger);
    VkDebugUtilsMessengerEXT messenger{}; assert(createMessenger(instance, &debug, nullptr, &messenger) == VK_SUCCESS);
    uint32_t physicalCount = 0; assert(vkEnumeratePhysicalDevices(instance, &physicalCount, nullptr) == VK_SUCCESS && physicalCount);
    std::vector<VkPhysicalDevice> physicals(physicalCount);
    assert(vkEnumeratePhysicalDevices(instance, &physicalCount, physicals.data()) == VK_SUCCESS);
    VkPhysicalDevice physical = physicals[0];
    VkFormatProperties format{}; vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R16G16B16A16_SFLOAT, &format);
    assert((format.optimalTilingFeatures & (VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
        VK_FORMAT_FEATURE_TRANSFER_DST_BIT)) == (VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
        VK_FORMAT_FEATURE_TRANSFER_DST_BIT));
    uint32_t familyCount = 0; vkGetPhysicalDeviceQueueFamilyProperties(physical, &familyCount, nullptr);
    std::vector<VkQueueFamilyProperties> families(familyCount); vkGetPhysicalDeviceQueueFamilyProperties(physical, &familyCount, families.data());
    uint32_t family = 0;
    while (family < familyCount && (families[family].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) !=
        (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) ++family;
    assert(family < familyCount);
    float priority = 1.f;
    VkDeviceQueueCreateInfo queueInfo{}; queueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queueInfo.queueFamilyIndex = family; queueInfo.queueCount = 1; queueInfo.pQueuePriorities = &priority;
    VkDeviceCreateInfo deviceInfo{}; deviceInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    deviceInfo.queueCreateInfoCount = 1; deviceInfo.pQueueCreateInfos = &queueInfo;
    VkDevice device{}; assert(vkCreateDevice(physical, &deviceInfo, nullptr, &device) == VK_SUCCESS);
    VkQueue queue{}; vkGetDeviceQueue(device, family, 0, &queue);
    Buffer source = makeHostBuffer(physical, device, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 2 * TILE_BYTE_SIZE);
    Buffer dest = makeHostBuffer(physical, device, VK_BUFFER_USAGE_TRANSFER_DST_BIT, 2 * TILE_BYTE_SIZE);
    auto* src = static_cast<std::uint8_t*>(source.mapped);
    for (std::size_t i = 0; i < 2 * TILE_BYTE_SIZE; ++i) src[i] = static_cast<std::uint8_t>((i * 37 + i / 17) & 255);
    std::memset(dest.mapped, 0, 2 * TILE_BYTE_SIZE);
    Image a = makeImage(physical, device), b = makeImage(physical, device);
    VkCommandPoolCreateInfo poolInfo{}; poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    poolInfo.queueFamilyIndex = family; VkCommandPool pool{}; assert(vkCreateCommandPool(device, &poolInfo, nullptr, &pool) == VK_SUCCESS);
    VkCommandBufferAllocateInfo commandInfo{}; commandInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    commandInfo.commandPool = pool; commandInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; commandInfo.commandBufferCount = 1;
    VkCommandBuffer cmd{}; assert(vkAllocateCommandBuffers(device, &commandInfo, &cmd) == VK_SUCCESS);
    VkCommandBufferBeginInfo begin{}; begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT; assert(vkBeginCommandBuffer(cmd, &begin) == VK_SUCCESS);
    VulkanCelUploadTile tiles[] = {{0, 0, a.image, 0}, {1, 0, b.image, TILE_BYTE_SIZE}};
    assert(recordVulkanCelUpload(cmd, source.buffer, 2 * TILE_BYTE_SIZE, 512, 256, tiles, 2));
    VulkanCelReadbackTile readTiles[] = {{0, 0, a.image, 0}, {1, 0, b.image, TILE_BYTE_SIZE}};
    assert(recordVulkanCelReadback(cmd, dest.buffer, 2 * TILE_BYTE_SIZE, 512, 256, readTiles, 2));
    assert(vkEndCommandBuffer(cmd) == VK_SUCCESS);
    VkFenceCreateInfo fenceInfo{}; fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence fence{}; assert(vkCreateFence(device, &fenceInfo, nullptr, &fence) == VK_SUCCESS);
    VkSubmitInfo submit{}; submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO; submit.commandBufferCount = 1; submit.pCommandBuffers = &cmd;
    assert(vkQueueSubmit(queue, 1, &submit, fence) == VK_SUCCESS);
    assert(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX) == VK_SUCCESS);
    assert(std::memcmp(source.mapped, dest.mapped, 2 * TILE_BYTE_SIZE) == 0);
    testReadbackToStorage(static_cast<const std::uint8_t*>(dest.mapped));

    // Exercise the real resource-owning batch on the software Vulkan driver.
    {
        CelVulkanImageSet ready;
        CelVulkanUploadBatch batch;
        assert(batch.initialize(physical, device, family, 512, 256, 2, 64u * 1024u * 1024u) == VK_SUCCESS);
        assert(!batch.take(ready) && batch.poll() == VK_ERROR_INITIALIZATION_FAILED);
        assert(!batch.stage(0, 0, nullptr, TILE_BYTE_SIZE));
        assert(!batch.stage(2, 0, src, TILE_BYTE_SIZE));
        assert(!batch.stage(0, 0, src, TILE_BYTE_SIZE - 1));
        assert(batch.stage(0, 0, src, TILE_BYTE_SIZE));
        assert(!batch.stage(0, 0, src, TILE_BYTE_SIZE));
        assert(batch.submit(queue) == VK_ERROR_INITIALIZATION_FAILED); // incomplete, retryable
        assert(batch.stage(1, 0, src + TILE_BYTE_SIZE, TILE_BYTE_SIZE));
        assert(batch.submit(queue) == VK_SUCCESS);
        assert(!batch.stage(0, 0, src, TILE_BYTE_SIZE));
        assert(!batch.take(ready)); // only wait/poll can mark completion
        assert(batch.wait(UINT64_MAX) == VK_SUCCESS);
        assert(batch.take(ready) && ready.size() == 2 && !ready.vacant());
        assert(!batch.take(ready));
        assert(ready.tiles()[0].x == 0 && ready.tiles()[1].x == 1);
        // An allocation failure must not touch the prior published set.
        CelVulkanUploadBatch tooSmall;
        assert(tooSmall.initialize(physical, device, family, 256, 256, 1, 0) == VK_ERROR_OUT_OF_DEVICE_MEMORY);
        assert(ready.size() == 2 && ready.tiles()[0].image != VK_NULL_HANDLE);
        // Copy the owned images back to verify both tile contents byte-for-byte.
        Buffer result = makeHostBuffer(physical, device, VK_BUFFER_USAGE_TRANSFER_DST_BIT, 2 * TILE_BYTE_SIZE);
        VkCommandBuffer cmd2{}; assert(vkAllocateCommandBuffers(device, &commandInfo, &cmd2) == VK_SUCCESS);
        assert(vkBeginCommandBuffer(cmd2, &begin) == VK_SUCCESS);
        for (int i = 0; i < 2; ++i) {
            VkBufferImageCopy region{}; region.bufferOffset = static_cast<VkDeviceSize>(i) * TILE_BYTE_SIZE;
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; region.imageExtent = {256, 256, 1};
            vkCmdCopyImageToBuffer(cmd2, ready.tiles()[i].image, VK_IMAGE_LAYOUT_GENERAL, result.buffer, 1, &region);
        }
        VkBufferMemoryBarrier host2{}; host2.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        host2.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; host2.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        host2.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; host2.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        host2.buffer = result.buffer; host2.size = VK_WHOLE_SIZE;
        vkCmdPipelineBarrier(cmd2, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &host2, 0, nullptr);
        assert(vkEndCommandBuffer(cmd2) == VK_SUCCESS);
        VkFence fence2{}; assert(vkCreateFence(device, &fenceInfo, nullptr, &fence2) == VK_SUCCESS);
        VkSubmitInfo submit2 = submit; submit2.pCommandBuffers = &cmd2;
        assert(vkQueueSubmit(queue, 1, &submit2, fence2) == VK_SUCCESS);
        assert(vkWaitForFences(device, 1, &fence2, VK_TRUE, UINT64_MAX) == VK_SUCCESS);
        assert(std::memcmp(source.mapped, result.mapped, 2 * TILE_BYTE_SIZE) == 0);
        vkDestroyFence(device, fence2, nullptr);
        vkUnmapMemory(device, result.memory); vkDestroyBuffer(device, result.buffer, nullptr); vkFreeMemory(device, result.memory, nullptr);
        ready.reset(); // consumer fence has completed
        CelVulkanUploadBatch blank; CelVulkanImageSet empty;
        assert(blank.initialize(physical, device, family, 512, 256, 0, 0) == VK_SUCCESS);
        assert(blank.submit(VK_NULL_HANDLE) == VK_SUCCESS && blank.take(empty) && empty.size() == 0);
        empty.reset();
        // A pending batch may be abandoned; its destructor waits for its fence.
        CelVulkanUploadBatch pending;
        assert(pending.initialize(physical, device, family, 256, 256, 1, 64u * 1024u * 1024u) == VK_SUCCESS);
        assert(pending.stage(0, 0, src, TILE_BYTE_SIZE) && pending.submit(queue) == VK_SUCCESS);
    }
    testSharedQueue(device, queue);
    testStorageToGpu(physical, device, family, queue, pool, src);
    testPublication(physical, device, family, queue, pool, src);
    testBlankCelTiles(physical, device, family, queue, pool);
    testComposite(physical, device, family, queue, pool, argv[1]);
    testStrokeSaveReopen(physical, device, family, queue, pool, argv[2]);
    vkDestroyFence(device, fence, nullptr); vkDestroyCommandPool(device, pool, nullptr);
    vkDestroyImage(device, a.image, nullptr); vkFreeMemory(device, a.memory, nullptr);
    vkDestroyImage(device, b.image, nullptr); vkFreeMemory(device, b.memory, nullptr);
    vkUnmapMemory(device, source.memory); vkDestroyBuffer(device, source.buffer, nullptr); vkFreeMemory(device, source.memory, nullptr);
    vkUnmapMemory(device, dest.memory); vkDestroyBuffer(device, dest.buffer, nullptr); vkFreeMemory(device, dest.memory, nullptr);
    vkDestroyDevice(device, nullptr);
    destroyMessenger(instance, messenger, nullptr); vkDestroyInstance(instance, nullptr);
    assert(errors == 0);
    std::cout << "animation cel Vulkan GPU upload/readback passed with validation\n";
}
