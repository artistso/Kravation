#pragma once

// The producer uses -1 only after a synchronous completion fallback. A valid
// fd is consumed exactly once. Successful Vulkan sync-fd import transfers fd
// ownership to Vulkan; on failure the caller still owns it and must first prove
// the producer completed before submitting without a semaphore wait.
enum class NativeFenceImport { AlreadyComplete, SemaphoreWait, Failed };
enum class NativeFenceImportAttempt { Transferred, RetryOnCpu, Fatal };

template<class Import, class CpuWait, class Close>
NativeFenceImport importNativeFenceOrWait(int fd, Import import, CpuWait cpuWait, Close closeFd) {
    if (fd == -1) return NativeFenceImport::AlreadyComplete;
    if (fd < -1) return NativeFenceImport::Failed;
    const auto attempt = import(fd);
    if (attempt == NativeFenceImportAttempt::Transferred) return NativeFenceImport::SemaphoreWait;
    const bool complete = attempt == NativeFenceImportAttempt::RetryOnCpu && cpuWait(fd);
    closeFd(fd);
    return complete ? NativeFenceImport::AlreadyComplete : NativeFenceImport::Failed;
}
