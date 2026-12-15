#pragma once

// Caller serializes all surface users and must separately establish GLES
// completion and resource/context ownership. Device idle covers prior Vulkan
// queue work only; it does not repair an uncertain fallback submission or
// prevent future submissions. Failure must leave shared surfaces untouched.
template<class WaitDevice, class RetireFallback, class Fail>
bool retireSharedSurfaceVulkanUsers(WaitDevice waitDevice, RetireFallback retireFallback, Fail fail) {
    if (!waitDevice() || !retireFallback()) { fail(); return false; }
    return true;
}
