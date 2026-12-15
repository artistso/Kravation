#pragma once

// The GLES creation/clear operations precede a Vulkan clear of the shared
// canvas. Export must order ALL prior GLES work (or synchronously finish it);
// clear consumes the exported fd even on failure and returns either a Vulkan
// completion fd, -1 for proven synchronous completion, or failureSentinel.
// wait consumes the completion fd and establishes Vulkan-to-GLES ordering.
// This function itself does not own resources, validate a context, flush GL,
// submit GPU commands or recover from failures; injected operations must honor
// those contracts and the caller must stop use of the surfaces on failure.
template<class Export, class Clear, class Wait, class Fail>
bool initializeSharedCanvas(int failureSentinel, Export exportFence, Clear clear, Wait wait, Fail fail) {
    const int glFd = exportFence();
    const int vkFd = clear(glFd);
    if (vkFd == failureSentinel) { fail(); return false; }
    if (!wait(vkFd)) { fail(); return false; }
    return true;
}
