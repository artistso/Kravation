#pragma once
#include "animation/cel_tile_upload.h"
#include "animation/cel_vulkan_batch.h"
#include <atomic>
#include <mutex>
#include <optional>

namespace animation {

// Renderer-provided boundary. Called synchronously after the upload fence has
// completed, on the worker calling the sink. An implementation must marshal to
// its render owner if needed. On false it must leave both visible state and
// `ready` unchanged. On true it must move `ready` into renderer ownership (e.g.
// swap it into a vacant slot), and keep the replaced images alive until all
// prior GPU readers finish. It must not call back into the workspace. This is
// not implemented by the current app renderer.
class CelVulkanPublisher {
public:
    virtual ~CelVulkanPublisher() = default;
    virtual bool install(const CelUploadInfo& info, CelVulkanImageSet& ready) noexcept = 0;
};

// Synchronous, single-use bridge from cel storage to private Vulkan images.
// Must run on a worker, never on a render/input thread. All queue submitters
// must use the SAME external mutex; when integrated with the Android renderer,
// this must be VulkanContext::queueSync.mutex(). This is not integrated yet. The
// publisher controls renderer-thread publication and retirement. The device,
// queue, mutex, publisher and optional cancel flag must outlive this object.
// Cancellation is best effort: once install begins it may be too late; waiting
// for a submitted GPU batch during cancellation/destruction can still block.
class CelVulkanTileSink final : public CelTileUploadSink {
public:
    CelVulkanTileSink(VkPhysicalDevice physical, VkDevice device, std::uint32_t family, VkQueue queue,
        std::mutex& queueMutex, VkDeviceSize deviceBudget, CelVulkanPublisher& publisher,
        const std::atomic_bool* cancelled = nullptr) noexcept;
    ~CelVulkanTileSink() override = default;
    bool begin(const CelUploadInfo& info) noexcept override;
    bool stage(std::uint32_t x, std::uint32_t y, const std::uint8_t* bytes, std::size_t size) noexcept override;
    bool publish() noexcept override;
    void abort() noexcept override;
private:
    bool isCancelled() const noexcept { return cancelled_ && cancelled_->load(std::memory_order_acquire); }
    VkPhysicalDevice physical_;
    VkDevice device_;
    std::uint32_t family_;
    VkQueue queue_;
    std::mutex& queueMutex_;
    VkDeviceSize budget_;
    CelVulkanPublisher& publisher_;
    const std::atomic_bool* cancelled_;
    CelUploadInfo info_{};
    std::optional<CelVulkanUploadBatch> batch_;
    bool used_ = false;
};
} // namespace animation
