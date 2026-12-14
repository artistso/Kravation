#include "animation/cel_vulkan_batch.h"
#include "layers/tile_types.h"
#include <cstring>
#include <limits>
#include <utility>

namespace animation {
namespace {
uint32_t findType(const VkPhysicalDeviceMemoryProperties& properties, uint32_t bits,
                  VkMemoryPropertyFlags required) {
    for (uint32_t i = 0; i < properties.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (properties.memoryTypes[i].propertyFlags & required) == required) return i;
    return UINT32_MAX;
}
bool alignedAdd(VkDeviceSize& offset, VkDeviceSize alignment, VkDeviceSize size, VkDeviceSize& at) {
    if (!alignment) return false;
    const VkDeviceSize rem = offset % alignment;
    const VkDeviceSize padding = rem ? alignment - rem : 0;
    const auto max = std::numeric_limits<VkDeviceSize>::max();
    if (padding > max - offset || size > max - (offset + padding)) return false;
    at = offset + padding;
    offset = at + size;
    return true;
}
}

void CelVulkanImageSet::reset() noexcept {
    if (device_ != VK_NULL_HANDLE) {
        for (std::size_t i = 0; i < count_; ++i) {
            if (tiles_[i].view != VK_NULL_HANDLE) vkDestroyImageView(device_, tiles_[i].view, nullptr);
            if (tiles_[i].image != VK_NULL_HANDLE) vkDestroyImage(device_, tiles_[i].image, nullptr);
        }
        if (memory_ != VK_NULL_HANDLE) vkFreeMemory(device_, memory_, nullptr);
    }
    device_ = VK_NULL_HANDLE; memory_ = VK_NULL_HANDLE; count_ = 0; tiles_ = {};
}

const CelVulkanImageSet::Tile* CelVulkanImageSet::find(std::uint32_t x, std::uint32_t y) const noexcept {
    for (std::size_t i = 0; i < count_; ++i)
        if (tiles_[i].x == x && tiles_[i].y == y) return &tiles_[i];
    return nullptr;
}

void CelVulkanImageSet::swap(CelVulkanImageSet& other) noexcept {
    using std::swap;
    swap(device_, other.device_);
    swap(memory_, other.memory_);
    swap(count_, other.count_);
    swap(tiles_, other.tiles_);
}

CelVulkanUploadBatch::~CelVulkanUploadBatch() {
    if (state_ == State::Pending) {
        const VkResult result = vkWaitForFences(device_, 1, &fence_, VK_TRUE, UINT64_MAX);
        if (result != VK_SUCCESS && result != VK_ERROR_DEVICE_LOST) return;
    }
    cleanup();
}

void CelVulkanUploadBatch::cleanup() noexcept {
    if (device_ == VK_NULL_HANDLE) return;
    if (mapped_) vkUnmapMemory(device_, stagingMemory_);
    if (staging_ != VK_NULL_HANDLE) vkDestroyBuffer(device_, staging_, nullptr);
    if (stagingMemory_ != VK_NULL_HANDLE) vkFreeMemory(device_, stagingMemory_, nullptr);
    for (std::size_t i = 0; i < count_; ++i) {
        if (views_[i] != VK_NULL_HANDLE) vkDestroyImageView(device_, views_[i], nullptr);
        if (tiles_[i].image != VK_NULL_HANDLE) vkDestroyImage(device_, tiles_[i].image, nullptr);
    }
    if (imageMemory_ != VK_NULL_HANDLE) vkFreeMemory(device_, imageMemory_, nullptr);
    if (fence_ != VK_NULL_HANDLE) vkDestroyFence(device_, fence_, nullptr);
    if (pool_ != VK_NULL_HANDLE) vkDestroyCommandPool(device_, pool_, nullptr);
    mapped_ = nullptr; staging_ = VK_NULL_HANDLE; stagingMemory_ = VK_NULL_HANDLE;
    imageMemory_ = VK_NULL_HANDLE; fence_ = VK_NULL_HANDLE; pool_ = VK_NULL_HANDLE;
    command_ = VK_NULL_HANDLE; tiles_ = {}; views_ = {};
}

VkResult CelVulkanUploadBatch::initialize(VkPhysicalDevice physical, VkDevice device, std::uint32_t family,
    std::uint32_t width, std::uint32_t height, std::size_t count, VkDeviceSize deviceBudget) noexcept {
    if (state_ != State::Empty || physical == VK_NULL_HANDLE || device == VK_NULL_HANDLE ||
        !width || !height || width > 16384 || height > 16384 || count > kMaxVulkanCelUploadTiles ||
        count > static_cast<std::size_t>((width + TILE_SIZE - 1) / TILE_SIZE) * ((height + TILE_SIZE - 1) / TILE_SIZE))
        return VK_ERROR_INITIALIZATION_FAILED;
    device_ = device; width_ = width; height_ = height; count_ = count;
    state_ = State::Failed; // Destructor owns every partially created object.
    if (!count) { state_ = State::Building; return VK_SUCCESS; }
    VkFormatProperties formats{};
    vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R16G16B16A16_SFLOAT, &formats);
    constexpr VkFormatFeatureFlags need = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
        VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    if ((formats.optimalTilingFeatures & need) != need) return VK_ERROR_FORMAT_NOT_SUPPORTED;
    VkPhysicalDeviceMemoryProperties properties{};
    vkGetPhysicalDeviceMemoryProperties(physical, &properties);
    VkImageCreateInfo image{}; image.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    image.imageType = VK_IMAGE_TYPE_2D; image.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    image.extent = {TILE_SIZE, TILE_SIZE, 1}; image.mipLevels = 1; image.arrayLayers = 1;
    image.samples = VK_SAMPLE_COUNT_1_BIT; image.tiling = VK_IMAGE_TILING_OPTIMAL;
    image.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    image.sharingMode = VK_SHARING_MODE_EXCLUSIVE; image.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkDeviceSize allocationSize = 0;
    uint32_t commonTypes = UINT32_MAX;
    std::array<VkDeviceSize, kMaxVulkanCelUploadTiles> offsets{};
    for (std::size_t i = 0; i < count; ++i) {
        VkResult result = vkCreateImage(device, &image, nullptr, &tiles_[i].image);
        if (result != VK_SUCCESS) return result;
        VkMemoryRequirements req{}; vkGetImageMemoryRequirements(device, tiles_[i].image, &req);
        commonTypes &= req.memoryTypeBits;
        if (!alignedAdd(allocationSize, req.alignment, req.size, offsets[i]) || allocationSize > deviceBudget)
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    uint32_t imageType = findType(properties, commonTypes, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (imageType == UINT32_MAX) imageType = findType(properties, commonTypes, 0);
    if (imageType == UINT32_MAX) return VK_ERROR_FEATURE_NOT_PRESENT;
    VkMemoryAllocateInfo allocation{}; allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocation.allocationSize = allocationSize; allocation.memoryTypeIndex = imageType;
    VkResult result = vkAllocateMemory(device, &allocation, nullptr, &imageMemory_);
    if (result != VK_SUCCESS) return result;
    for (std::size_t i = 0; i < count; ++i) {
        result = vkBindImageMemory(device, tiles_[i].image, imageMemory_, offsets[i]);
        if (result != VK_SUCCESS) return result;
        VkImageViewCreateInfo view{}; view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        view.image = tiles_[i].image; view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        result = vkCreateImageView(device, &view, nullptr, &views_[i]);
        if (result != VK_SUCCESS) return result;
        tiles_[i].bufferOffset = static_cast<VkDeviceSize>(i) * TILE_BYTE_SIZE;
    }
    VkBufferCreateInfo buffer{}; buffer.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer.size = static_cast<VkDeviceSize>(count) * TILE_BYTE_SIZE;
    buffer.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT; buffer.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    result = vkCreateBuffer(device, &buffer, nullptr, &staging_);
    if (result != VK_SUCCESS) return result;
    VkMemoryRequirements bufferReq{}; vkGetBufferMemoryRequirements(device, staging_, &bufferReq);
    if (bufferReq.size > 64u * 1024u * 1024u) return VK_ERROR_OUT_OF_HOST_MEMORY;
    const uint32_t stagingType = findType(properties, bufferReq.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (stagingType == UINT32_MAX) return VK_ERROR_FEATURE_NOT_PRESENT;
    allocation.allocationSize = bufferReq.size; allocation.memoryTypeIndex = stagingType;
    result = vkAllocateMemory(device, &allocation, nullptr, &stagingMemory_);
    if (result != VK_SUCCESS) return result;
    result = vkBindBufferMemory(device, staging_, stagingMemory_, 0);
    if (result != VK_SUCCESS) return result;
    result = vkMapMemory(device, stagingMemory_, 0, buffer.size, 0, &mapped_);
    if (result != VK_SUCCESS) return result;
    VkCommandPoolCreateInfo pool{}; pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool.queueFamilyIndex = family;
    result = vkCreateCommandPool(device, &pool, nullptr, &pool_);
    if (result != VK_SUCCESS) return result;
    VkCommandBufferAllocateInfo cmd{}; cmd.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cmd.commandPool = pool_; cmd.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cmd.commandBufferCount = 1;
    result = vkAllocateCommandBuffers(device, &cmd, &command_);
    if (result != VK_SUCCESS) return result;
    VkFenceCreateInfo fence{}; fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    result = vkCreateFence(device, &fence, nullptr, &fence_);
    if (result != VK_SUCCESS) return result;
    state_ = State::Building;
    return VK_SUCCESS;
}

bool CelVulkanUploadBatch::stage(std::uint32_t x, std::uint32_t y, const void* data, std::size_t bytes) noexcept {
    if (state_ != State::Building || staged_ >= count_ || !data || bytes != TILE_BYTE_SIZE ||
        x >= (width_ + TILE_SIZE - 1) / TILE_SIZE || y >= (height_ + TILE_SIZE - 1) / TILE_SIZE) return false;
    for (std::size_t i = 0; i < staged_; ++i) if (tiles_[i].x == x && tiles_[i].y == y) return false;
    auto& tile = tiles_[staged_]; tile.x = x; tile.y = y;
    std::memcpy(static_cast<std::uint8_t*>(mapped_) + tile.bufferOffset, data, TILE_BYTE_SIZE);
    ++staged_; return true;
}

VkResult CelVulkanUploadBatch::submit(VkQueue queue) noexcept {
    if (state_ != State::Building || staged_ != count_) return VK_ERROR_INITIALIZATION_FAILED;
    if (!count_) { state_ = State::Complete; return VK_SUCCESS; }
    if (queue == VK_NULL_HANDLE) return VK_ERROR_INITIALIZATION_FAILED;
    VkCommandBufferBeginInfo begin{}; begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VkResult result = vkBeginCommandBuffer(command_, &begin);
    if (result != VK_SUCCESS) { state_ = State::Failed; return result; }
    if (!recordVulkanCelUpload(command_, staging_, static_cast<VkDeviceSize>(count_) * TILE_BYTE_SIZE,
        width_, height_, tiles_.data(), count_)) { state_ = State::Failed; return VK_ERROR_INITIALIZATION_FAILED; }
    result = vkEndCommandBuffer(command_);
    if (result != VK_SUCCESS) { state_ = State::Failed; return result; }
    VkSubmitInfo submit{}; submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1; submit.pCommandBuffers = &command_;
    result = vkQueueSubmit(queue, 1, &submit, fence_);
    state_ = result == VK_SUCCESS ? State::Pending : (result == VK_ERROR_DEVICE_LOST ? State::Lost : State::Failed);
    return result;
}
VkResult CelVulkanUploadBatch::poll() noexcept {
    if (state_ == State::Complete) return VK_SUCCESS;
    if (state_ == State::Lost) return VK_ERROR_DEVICE_LOST;
    if (state_ != State::Pending) return VK_ERROR_INITIALIZATION_FAILED;
    const VkResult result = vkGetFenceStatus(device_, fence_);
    if (result == VK_SUCCESS) state_ = State::Complete;
    else if (result == VK_ERROR_DEVICE_LOST) state_ = State::Lost;
    return result;
}
VkResult CelVulkanUploadBatch::wait(std::uint64_t timeout) noexcept {
    if (state_ == State::Complete) return VK_SUCCESS;
    if (state_ == State::Lost) return VK_ERROR_DEVICE_LOST;
    if (state_ != State::Pending) return VK_ERROR_INITIALIZATION_FAILED;
    const VkResult result = vkWaitForFences(device_, 1, &fence_, VK_TRUE, timeout);
    if (result == VK_SUCCESS) state_ = State::Complete;
    else if (result == VK_ERROR_DEVICE_LOST) state_ = State::Lost;
    return result;
}
bool CelVulkanUploadBatch::take(CelVulkanImageSet& out) noexcept {
    if (state_ != State::Complete || !out.vacant()) return false;
    out.device_ = device_; out.memory_ = imageMemory_; out.count_ = count_;
    for (std::size_t i = 0; i < count_; ++i) {
        out.tiles_[i] = {tiles_[i].x, tiles_[i].y, tiles_[i].image, views_[i]};
        tiles_[i].image = VK_NULL_HANDLE; views_[i] = VK_NULL_HANDLE;
    }
    imageMemory_ = VK_NULL_HANDLE; state_ = State::Taken;
    return true;
}
} // namespace animation
