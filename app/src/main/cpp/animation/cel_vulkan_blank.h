#pragma once
#include "animation/cel_gpu_workspace.h"
#include "animation/cel_vulkan_publication.h"
#include <mutex>

namespace animation {
enum class CelBlankResult { Published, NotReady, NotBlank, TooManyTiles, ResourceFailure, PublicationChanged, GpuUncertain };

// Experimental worker-only preparation of a *saved, empty* independent cel.
// Allocates zero-initialized private GPU tiles for the ENTIRE canvas (up to 64),
// then publishes them only after the upload fence succeeds and publication has
// not changed. Refuses an already-published instance of the same cel, staged or
// GPU-dirty edits, unsaved work, nonblank cels and over-limit dimensions. Does
// not modify the animation index or painting layers. Only a later guarded write,
// readback and save make marks durable. Allocated blank tiles are not saved.
//
// Caller must exclusively serialize the workspace and all writes/switches for
// the entire call, use the SAME queue mutex for all submitters, and keep the
// queue/device alive until every GPU task is completed. Do not run on a render,
// input or lifecycle thread: allocation and fence waits block. deviceBudget caps
// image allocation ONLY; staging can consume up to another 64 MiB plus one CPU
// tile, and prior published images may coexist. An uncertain result freezes the
// workspace and the caller must retain the device/resources until completion is
// independently proven. No Android renderer, dynamic sparse growth, undo, GLES
// synchronization or device-loss recovery is provided. Not safe for artwork.
CelBlankResult publishBlankCelTiles(CelGpuWorkspace& workspace, CelVulkanPublication& publication,
    VkPhysicalDevice physical, VkDevice device, std::uint32_t family, VkQueue queue,
    std::mutex& queueMutex, VkDeviceSize deviceBudget);
} // namespace animation
