#include "animation/cel_vulkan_readback_batch.h"
#include "layers/tile_types.h"

namespace animation {
CelVulkanReadbackBatch::~CelVulkanReadbackBatch() {
    if (state_ == State::Pending) {
        const VkResult result = vkWaitForFences(device_, 1, &fence_, VK_TRUE, UINT64_MAX);
        if (result != VK_SUCCESS && result != VK_ERROR_DEVICE_LOST) return;
    }
    cleanup();
}
void CelVulkanReadbackBatch::cleanup() noexcept {
    if (device_ == VK_NULL_HANDLE) return;
    if (mapped_) vkUnmapMemory(device_, memory_);
    if (buffer_ != VK_NULL_HANDLE) vkDestroyBuffer(device_, buffer_, nullptr);
    if (memory_ != VK_NULL_HANDLE) vkFreeMemory(device_, memory_, nullptr);
    if (fence_ != VK_NULL_HANDLE) vkDestroyFence(device_, fence_, nullptr);
    if (pool_ != VK_NULL_HANDLE) vkDestroyCommandPool(device_, pool_, nullptr);
    mapped_ = nullptr; buffer_ = VK_NULL_HANDLE; memory_ = VK_NULL_HANDLE;
    fence_ = VK_NULL_HANDLE; pool_ = VK_NULL_HANDLE; command_ = VK_NULL_HANDLE;
}
VkResult CelVulkanReadbackBatch::initialize(VkPhysicalDevice physical, VkDevice device, std::uint32_t family,
    std::uint32_t width, std::uint32_t height, const Source* sources, std::size_t count, VkDeviceSize budget) noexcept {
    if (state_ != State::Empty || physical == VK_NULL_HANDLE || device == VK_NULL_HANDLE ||
        !width || !height || width > 16384 || height > 16384 || !sources || !count || count > kMaxVulkanCelReadbackTiles)
        return VK_ERROR_INITIALIZATION_FAILED;
    const auto cols = (width + TILE_SIZE - 1) / TILE_SIZE, rows = (height + TILE_SIZE - 1) / TILE_SIZE;
    for (std::size_t i = 0; i < count; ++i) {
        if (sources[i].image == VK_NULL_HANDLE || sources[i].x >= cols || sources[i].y >= rows) return VK_ERROR_INITIALIZATION_FAILED;
        for (std::size_t j = 0; j < i; ++j)
            if (sources[i].image == sources[j].image || (sources[i].x == sources[j].x && sources[i].y == sources[j].y))
                return VK_ERROR_INITIALIZATION_FAILED;
    }
    device_ = device; width_ = width; height_ = height; count_ = count; state_ = State::Failed;
    for (std::size_t i = 0; i < count; ++i)
        tiles_[i] = {sources[i].x, sources[i].y, sources[i].image, static_cast<VkDeviceSize>(i) * TILE_BYTE_SIZE};
    VkBufferCreateInfo buffer{}; buffer.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer.size = static_cast<VkDeviceSize>(count) * TILE_BYTE_SIZE;
    buffer.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT; buffer.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkResult result = vkCreateBuffer(device, &buffer, nullptr, &buffer_);
    if (result != VK_SUCCESS) return result;
    VkMemoryRequirements req{}; vkGetBufferMemoryRequirements(device, buffer_, &req);
    if (req.size < buffer.size || req.size > budget || req.size > 64u * 1024u * 1024u) return VK_ERROR_OUT_OF_HOST_MEMORY;
    VkPhysicalDeviceMemoryProperties properties{}; vkGetPhysicalDeviceMemoryProperties(physical, &properties);
    uint32_t type = UINT32_MAX;
    for (uint32_t i = 0; i < properties.memoryTypeCount; ++i) {
        constexpr VkMemoryPropertyFlags required = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        if ((req.memoryTypeBits & (1u << i)) && (properties.memoryTypes[i].propertyFlags & required) == required) { type = i; break; }
    }
    if (type == UINT32_MAX) return VK_ERROR_FEATURE_NOT_PRESENT;
    VkMemoryAllocateInfo allocation{}; allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocation.allocationSize = req.size; allocation.memoryTypeIndex = type;
    result = vkAllocateMemory(device, &allocation, nullptr, &memory_);
    if (result != VK_SUCCESS) return result;
    result = vkBindBufferMemory(device, buffer_, memory_, 0);
    if (result != VK_SUCCESS) return result;
    result = vkMapMemory(device, memory_, 0, buffer.size, 0, &mapped_);
    if (result != VK_SUCCESS) return result;
    VkCommandPoolCreateInfo pool{}; pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO; pool.queueFamilyIndex = family;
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
VkResult CelVulkanReadbackBatch::submit(VkQueue queue) noexcept {
    if (state_ != State::Building || queue == VK_NULL_HANDLE) return VK_ERROR_INITIALIZATION_FAILED;
    VkCommandBufferBeginInfo begin{}; begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VkResult result = vkBeginCommandBuffer(command_, &begin);
    if (result != VK_SUCCESS) { state_ = State::Failed; return result; }
    if (!recordVulkanCelReadback(command_, buffer_, static_cast<VkDeviceSize>(count_) * TILE_BYTE_SIZE,
        width_, height_, tiles_.data(), count_)) { state_ = State::Failed; return VK_ERROR_INITIALIZATION_FAILED; }
    result = vkEndCommandBuffer(command_);
    if (result != VK_SUCCESS) { state_ = State::Failed; return result; }
    VkSubmitInfo submit{}; submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1; submit.pCommandBuffers = &command_;
    result = vkQueueSubmit(queue, 1, &submit, fence_);
    state_ = result == VK_SUCCESS ? State::Pending : (result == VK_ERROR_DEVICE_LOST ? State::Lost : State::Failed);
    return result;
}
VkResult CelVulkanReadbackBatch::poll() noexcept {
    if (state_ == State::Complete) return VK_SUCCESS;
    if (state_ == State::Lost) return VK_ERROR_DEVICE_LOST;
    if (state_ != State::Pending) return VK_ERROR_INITIALIZATION_FAILED;
    const VkResult result = vkGetFenceStatus(device_, fence_);
    if (result == VK_SUCCESS) state_ = State::Complete;
    else if (result == VK_ERROR_DEVICE_LOST) state_ = State::Lost;
    return result;
}
VkResult CelVulkanReadbackBatch::wait(std::uint64_t timeout) noexcept {
    if (state_ == State::Complete) return VK_SUCCESS;
    if (state_ == State::Lost) return VK_ERROR_DEVICE_LOST;
    if (state_ != State::Pending) return VK_ERROR_INITIALIZATION_FAILED;
    const VkResult result = vkWaitForFences(device_, 1, &fence_, VK_TRUE, timeout);
    if (result == VK_SUCCESS) state_ = State::Complete;
    else if (result == VK_ERROR_DEVICE_LOST) state_ = State::Lost;
    return result;
}
bool CelVulkanReadbackBatch::pixels(std::size_t index, const std::uint8_t*& out) const noexcept {
    if (state_ != State::Complete || index >= count_ || !mapped_) return false;
    out = static_cast<const std::uint8_t*>(mapped_) + tiles_[index].bufferOffset;
    return true;
}
} // namespace animation
