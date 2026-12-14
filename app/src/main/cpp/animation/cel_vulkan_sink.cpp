#include "animation/cel_vulkan_sink.h"

namespace animation {
CelVulkanTileSink::CelVulkanTileSink(VkPhysicalDevice physical, VkDevice device, std::uint32_t family, VkQueue queue,
    std::mutex& queueMutex, VkDeviceSize budget, CelVulkanPublisher& publisher, const std::atomic_bool* cancelled) noexcept
    : physical_(physical), device_(device), family_(family), queue_(queue), queueMutex_(queueMutex),
      budget_(budget), publisher_(publisher), cancelled_(cancelled) {}

bool CelVulkanTileSink::begin(const CelUploadInfo& info) noexcept {
    if (used_ || isCancelled() || queue_ == VK_NULL_HANDLE) return false;
    used_ = true;
    info_ = info;
    batch_.emplace();
    return batch_->initialize(physical_, device_, family_, info.width, info.height, info.tileCount, budget_) == VK_SUCCESS;
}
bool CelVulkanTileSink::stage(std::uint32_t x, std::uint32_t y, const std::uint8_t* bytes, std::size_t size) noexcept {
    return batch_.has_value() && !isCancelled() && batch_->stage(x, y, bytes, size);
}
bool CelVulkanTileSink::publish() noexcept {
    if (!batch_ || isCancelled()) return false;
    VkResult status;
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (isCancelled()) return false;
        status = batch_->submit(queue_);
    }
    if (status != VK_SUCCESS) return false;
    do {
        if (isCancelled()) return false;
        status = batch_->wait(50'000'000); // 50 ms; abort still waits for GPU safety.
    } while (status == VK_TIMEOUT);
    if (status != VK_SUCCESS || isCancelled()) return false;
    CelVulkanImageSet ready;
    if (!batch_->take(ready) || isCancelled()) return false;
    // The publisher is trusted to obey its ownership and rollback contract.
    const bool installed = publisher_.install(info_, ready);
    if (!installed) return false;
    // A conforming publisher consumes the set. Returning false if it does not
    // prevents silently selecting a cel whose private images would be freed.
    return ready.vacant();
}
void CelVulkanTileSink::abort() noexcept { batch_.reset(); }
} // namespace animation
