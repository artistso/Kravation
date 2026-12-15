#pragma once

// Consume a native sync fd and establish Vulkan-to-GLES ordering. A successful
// EGL import transfers fd ownership; a failed import does not. Keep a duplicate
// until EGL confirms that it enqueued/completed the wait so failure can fall
// back to a CPU wait. If duplication fails, wait on the original instead.
// The caller must supply a valid current GLES context, a sync_file fd and a CPU
// wait that checks both completion and fence error status. Only -1 means the
// producer has ALREADY completed. Other negative values are errors.
// This does not recover context/device loss or prove subsequent GLES work.
template<class Sync, class Duplicate, class Import, class Wait, class Destroy, class CpuWait, class Close>
bool waitNativeFenceOrCpu(int fd, Sync invalid, Duplicate duplicate, Import import, Wait wait,
                          Destroy destroy, CpuWait cpuWait, Close closeFd) {
    if (fd == -1) return true;
    if (fd < -1) return false;
    const int backup = duplicate(fd);
    if (backup < 0) {
        const bool ok = cpuWait(fd);
        closeFd(fd);
        return ok;
    }
    const Sync sync = import(fd);
    if (sync == invalid) {
        closeFd(fd); // import failed; still owned here
        const bool ok = cpuWait(backup);
        closeFd(backup);
        return ok;
    }
    // EGL owns fd from here onward, regardless of the wait's outcome.
    const bool ok = wait(sync);
    destroy(sync);
    const bool completed = ok || cpuWait(backup);
    closeFd(backup);
    return completed;
}
