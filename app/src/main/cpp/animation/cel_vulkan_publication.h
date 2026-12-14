#pragma once
#include "animation/cel_vulkan_sink.h"
#include <array>
#include <cstdint>
#include <memory>
#include <mutex>

namespace animation {

// Experimental single-queue publication/retirement owner. All access to the
// active set must go through Use, and every successful GPU submission that can
// read it must be marked with an increasing serial while the Use lock is held.
// The renderer supplies a completed serial only after its fences establish that
// ALL reads through that serial have completed on the same ordered queue.
// This class neither submits commands nor waits on Vulkan fences itself.
//
// Not integrated with LayerDocument. It cannot coordinate external queues,
// GLES fences, device loss or renderer lifecycle by itself. All owners, Uses,
// and workers must stop before destruction. Explicit shutdownAfterQueueIdle()
// is required while the device remains alive. Without it, possibly in-use image
// owners are intentionally leaked rather than freed unsafely.
class CelVulkanPublication final : public CelVulkanPublisher {
public:
    static constexpr std::size_t kRetiredCapacity = 3;
    CelVulkanPublication() noexcept;
    ~CelVulkanPublication() override;
    CelVulkanPublication(const CelVulkanPublication&) = delete;
    CelVulkanPublication& operator=(const CelVulkanPublication&) = delete;

    class Use {
    public:
        ~Use();
        Use(const Use&) = delete;
        Use& operator=(const Use&) = delete;
        // Pointer is borrowed only until this Use is destroyed. Once acquired,
        // either report the successful submit or explicitly discard unused work.
        const CelVulkanImageSet* images() noexcept;
        CelUploadInfo info() const noexcept;
        bool submitted(std::uint64_t serial) noexcept;
        // Caller certifies ALL commands using this borrow have completed on the
        // GPU, including failed operations; no future use of the pointers exists.
        // The lock must have remained held throughout. Not a fence or a wait.
        bool completedSynchronously() noexcept;
        void discard() noexcept;
    private:
        friend class CelVulkanPublication;
        explicit Use(CelVulkanPublication& owner);
        CelVulkanPublication& owner_;
        std::unique_lock<std::mutex> lock_;
        bool exposed_ = false, settled_ = false;
    };

    Use lockForRecording() { return Use(*this); }
    // Installs without deleting old images. Returns false without changing
    // either owner or ready when retirement is full, invalid, or unsafe.
    bool install(const CelUploadInfo& info, CelVulkanImageSet& ready) noexcept override;
    // Caller certifies completion for all relevant GPU submissions <= serial.
    // Completed serials must never go backwards. Never called on touch paths.
    bool collectCompleted(std::uint64_t serial) noexcept;
    // Only after the caller has stopped all users and verified queue/device
    // idle. Recovers an unreported Use and frees retired resources.
    void recoverAfterQueueIdle() noexcept;
    // Only after all users are stopped and all relevant GPU queues are idle.
    // Closes publication and frees every owned image/view.
    void shutdownAfterQueueIdle() noexcept;
    bool unsafe() noexcept;

private:
    struct Retired { std::unique_ptr<CelVulkanImageSet> images; std::uint64_t serial = 0; };
    std::mutex mutex_;
    std::unique_ptr<CelVulkanImageSet> active_;
    std::array<Retired, kRetiredCapacity> retired_{};
    CelUploadInfo info_{};
    std::uint64_t activeLastUse_ = 0, lastSubmitted_ = 0, completed_ = 0;
    bool unsafe_ = false, closed_ = false;
};
} // namespace animation
