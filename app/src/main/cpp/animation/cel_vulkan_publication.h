#pragma once
#include "animation/cel_vulkan_sink.h"
#include <array>
#include <cstdint>
#include <memory>
#include <mutex>

namespace animation {

// Experimental single-queue publication/retirement owner. All access to the
// active set must go through Use or a synchronous readback Pin. Every normal
// GPU submission that can read it must be marked with an increasing serial
// while the Use lock is held.
// The renderer supplies a completed serial only after its fences establish that
// ALL reads through that serial have completed on the same ordered queue.
// This class neither submits commands nor waits on Vulkan fences itself.
//
// Not integrated with LayerDocument. It cannot coordinate external queues,
// GLES fences, device loss or renderer lifecycle by itself. All owners, Uses,
// Pins and workers must stop before destruction; the owner must outlive every Pin. Explicit shutdownAfterQueueIdle()
// is required while the device remains alive. Without it, possibly in-use image
// owners are intentionally leaked rather than freed unsafely.
class CelVulkanPublication final : public CelVulkanPublisher {
public:
    static constexpr std::size_t kRetiredCapacity = 3;
    static constexpr std::size_t kMaxPins = 8;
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
        void discard() noexcept;
    private:
        friend class CelVulkanPublication;
        explicit Use(CelVulkanPublication& owner);
        CelVulkanPublication& owner_;
        std::unique_lock<std::mutex> lock_;
        bool exposed_ = false, settled_ = false;
    };

    // A Pin keeps the current image set stable without keeping the publication
    // mutex locked during a synchronous worker readback. It prevents install,
    // recovery and shutdown until settled; normal Use acquisitions can proceed.
    // It does NOT freeze writes, wait on GPU work, protect other queues, or keep
    // the device/owner alive. The caller must serialize workspace access and
    // freeze/order all writes, and must not retain pointers after settlement.
    // finish(true) certifies that NO GPU work was submitted, or that ALL work
    // using the borrowed images has completed. A missing/false settlement marks
    // the publication unsafe, preventing retirement until verified queue idle.
    class Pin {
    public:
        ~Pin();
        Pin(const Pin&) = delete;
        Pin& operator=(const Pin&) = delete;
        const CelVulkanImageSet* images() const noexcept { return owner_ ? images_ : nullptr; }
        CelUploadInfo info() const noexcept { return info_; }
        void finish(bool safe) noexcept;
    private:
        friend class CelVulkanPublication;
        Pin(CelVulkanPublication& owner, const CelVulkanImageSet* images, CelUploadInfo info)
            : owner_(&owner), images_(images), info_(info) {}
        CelVulkanPublication* owner_;
        const CelVulkanImageSet* images_;
        CelUploadInfo info_;
    };
    Use lockForRecording() { return Use(*this); }
    std::unique_ptr<Pin> pinForSynchronousReadback() noexcept;
    // Installs without deleting old images. Returns false without changing
    // either owner or ready when pinned, retirement is full, invalid, or unsafe.
    bool install(const CelUploadInfo& info, CelVulkanImageSet& ready) noexcept override;
    // Capture and compare publication generation around off-thread preparation.
    // A replacement only succeeds if nothing was installed in the meantime.
    struct Snapshot { const CelVulkanPublication* owner = nullptr; std::uint64_t generation = 0; CelUploadInfo info{}; bool hasActive = false; };
    bool snapshot(Snapshot& out) noexcept;
    bool installIfUnchanged(const Snapshot& expected, const CelUploadInfo& info, CelVulkanImageSet& ready) noexcept;
    // Caller certifies completion for all relevant GPU submissions <= serial.
    // Completed serials must never go backwards. Never called on touch paths.
    bool collectCompleted(std::uint64_t serial) noexcept;
    // Only after the caller has stopped all users and verified queue/device
    // idle. Recovers an unreported Use and frees retired resources.
    bool recoverAfterQueueIdle() noexcept;
    // Only after all users are stopped and all relevant GPU queues are idle.
    // Closes publication and frees every owned image/view.
    bool shutdownAfterQueueIdle() noexcept;
    bool unsafe() noexcept;

private:
    bool installLocked(const CelUploadInfo& info, CelVulkanImageSet& ready) noexcept;
    struct Retired { std::unique_ptr<CelVulkanImageSet> images; std::uint64_t serial = 0; };
    std::mutex mutex_;
    std::unique_ptr<CelVulkanImageSet> active_;
    std::array<Retired, kRetiredCapacity> retired_{};
    CelUploadInfo info_{};
    std::uint64_t activeLastUse_ = 0, lastSubmitted_ = 0, completed_ = 0, generation_ = 0;
    std::size_t pins_ = 0;
    bool unsafe_ = false, closed_ = false;
};
} // namespace animation
