#pragma once
#include <vulkan/vulkan.h>

// Guard an operation before a stroke command buffer is submitted. A failure
// latches document health and consumes any still-owned GLES fence, including fd
// zero. Previously exported Vulkan fds remain the caller's responsibility.
// This does not roll back already submitted batches, undo allocations, wait on
// GPUs, or preserve artwork through process death. Caller must stop recording,
// discard this command buffer, and prevent clear/save after failure.
template<class Fail, class Close>
bool checkStrokeRecording(VkResult result, int& eglFenceFd, Fail fail, Close closeFd) {
    if (result == VK_SUCCESS) return true;
    if (eglFenceFd >= 0) { closeFd(eglFenceFd); eglFenceFd = -1; }
    fail(result);
    return false;
}
