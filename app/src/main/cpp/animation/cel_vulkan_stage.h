#pragma once
#include "animation/cel_gpu_workspace.h"
#include "animation/cel_vulkan_readback_batch.h"
#include "animation/cel_vulkan_publication.h"
#include <mutex>

namespace animation {
// Explicit dirty-tile source. A null image with blob=0 means erase; otherwise
// provide the actual 256x256 GENERAL-layout RGBA16F image and a fresh blob ID.
struct CelVulkanStageSource { CelDirtyCoord coord; VkImage image = VK_NULL_HANDLE; std::uint64_t blob = 0; };
enum class CelVulkanStageResult { Staged, NotReady, InvalidSources, ResourceFailure, StagingFailure, GpuUncertain };

// Experimental synchronous bridge: captures the GPU workspace's full dirty
// set, reads the provided images through an owned coherent buffer/fence, and
// stages all pixels/erasures atomically. A successful result is NOT durable;
// workspace.save() is still required. Failed validation/allocation/staging
// leaves dirty tiles retryable. Failed submit/wait freezes the workspace as
// uncertain; the caller must retain borrowed source images until completion is
// actually established (the batch may deliberately leak its resources).
//
// The caller MUST serialize every workspace access, freeze all GPU writers,
// supply the exact selected cel's correctly created images and a shared queue
// mutex used by ALL submitters, order prior writes on that queue, and retain the
// images/device/queue until GPU work completes. No GLES ownership, renderer
// handoff, undo, lifecycle or device-loss recovery is handled here. This does
// blocking GPU waits, compression and disk reads: never call it on the input or
// renderer thread. It is NOT wired to the Android canvas or safe for artwork.
CelVulkanStageResult stageCelVulkanDirtyTiles(CelGpuWorkspace& workspace,
    VkPhysicalDevice physical, VkDevice device, std::uint32_t family, VkQueue queue, std::mutex& queueMutex,
    const CelVulkanStageSource* sources, std::size_t count, VkDeviceSize stagingBudget);
// A blob ID of zero is an explicit erasure; it is accepted only if the
// published image set has no tile at that coordinate. Other IDs must refer to
// a present tile and must be fresh for the project.
struct CelPublishedStageTile { CelDirtyCoord coord; std::uint64_t blob = 0; };
// Like stageCelVulkanDirtyTiles, but resolves images while holding the published
// set's lock and rejects a track/frame/cel/dimensions mismatch. It holds that
// lock across blocking GPU wait and disk staging: WORKER ONLY; renderers must
// not wait on it from latency-sensitive threads. Writes must already be frozen
// and ordered; all workspace access must be externally serialized. This protects
// only this publication's image lifetimes, not other queues, GLES, device or
// renderer teardown. An uncertain GPU result leaves the publication unsafe and
// callers must retain device/images until completion is independently proven.
// The set is currently fixed-size: creating/removing tiles requires separate
// safe publication. This bridge is experimental and not connected to the app.
CelVulkanStageResult stagePublishedCelDirtyTiles(CelGpuWorkspace& workspace,
    CelVulkanPublication& publication, VkPhysicalDevice physical, VkDevice device,
    std::uint32_t family, VkQueue queue, std::mutex& queueMutex,
    const CelPublishedStageTile* tiles, std::size_t count, VkDeviceSize stagingBudget);
} // namespace animation
