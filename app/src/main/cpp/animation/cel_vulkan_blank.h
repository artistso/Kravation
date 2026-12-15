#pragma once
#include "animation/cel_gpu_workspace.h"
#include "animation/cel_vulkan_publication.h"
#include <mutex>

namespace animation {
enum class CelBlankResult { Published, NotReady, NotBlank, TooManyTiles, ResourceFailure, PublicationChanged, DataFailure, GpuUncertain };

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
// Same bounded preparation for any saved cel. Existing compressed tiles are
// verified and decoded into private images; missing tiles become transparent.
// Corrupt/missing data returns DataFailure without publication. Like the blank
// version, it refuses the same cel if already published and requires a clean,
// externally serialized workspace. It reads the store synchronously; never use
// on render/input/lifecycle threads. It does not change existing stored tiles.
CelBlankResult publishSavedCelTiles(CelGpuWorkspace& workspace, CelVulkanPublication& publication,
    VkPhysicalDevice physical, VkDevice device, std::uint32_t family, VkQueue queue,
    std::mutex& queueMutex, VkDeviceSize deviceBudget);
} // namespace animation

namespace animation {
// Worker-only experimental switch to a *writable* nonblank cel. The sink
// prepares the complete canvas (maximum 64 tiles) in private GPU images, fills
// missing sparse tiles with transparency, saves the staged source before
// publication, then installs only if the publication generation is unchanged.
// A blank exposure (no cel) is refused rather than silently made editable.
// A same-frame refresh with unsaved CPU edits is also refused. Failed staging,
// save or install keeps the old selection/publication; a source save can have
// succeeded before a failed install. No automatic GPU readback occurs: dirty or
// pending GPU writes must first be staged explicitly. On upload device/submit/
// wait uncertainty the workspace is frozen and the caller must retain the
// device/resources until completion is independently established.
//
// Caller serializes ALL workspace accesses and freezes/orders ALL GPU writers
// for the entire synchronous call; every queue user must share queueMutex.
// The publication, device and queue must outlive all work, including the
// previous publication's fence-backed retirement. deviceBudget caps new image
// allocation only, not staging, CPU buffers, previous/retired sets or driver
// overhead. The function blocks on disk, compression/decompression and GPU
// fences; never call from the input, renderer or lifecycle thread. It does not
// handle GLES fences, canvas invalidation, device recovery, undo or Android.
// This experimental code must not be used for user artwork.
SwitchResult switchWithWritableCelTiles(CelGpuWorkspace& workspace, CelVulkanPublication& publication,
    TrackId track, Frame frame, VkPhysicalDevice physical, VkDevice device,
    std::uint32_t family, VkQueue queue, std::mutex& queueMutex, VkDeviceSize deviceBudget);
} // namespace animation
