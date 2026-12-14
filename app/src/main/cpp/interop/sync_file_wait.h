#pragma once
#include <cerrno>
#include <linux/sync_file.h>
#include <poll.h>
#include <sys/ioctl.h>

// Wait indefinitely for a Linux sync_file and then inspect its fence status.
// POLLIN alone is not proof of successful GPU work: failed fences signal too.
// Does not own fd. Any invalid fd, ioctl failure, or error status fails closed.
// This can block indefinitely if a driver never signals: call only as a rare
// interop fallback, and account for the impact on the caller's thread.
inline bool waitForSuccessfulSyncFile(int fd) {
    pollfd pfd{fd, POLLIN, 0};
    int result;
    do { result = poll(&pfd, 1, -1); } while (result < 0 && errno == EINTR);
    if (result != 1 || !(pfd.revents & POLLIN) || (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))) return false;
    sync_file_info info{};
    do { result = ioctl(fd, SYNC_IOC_FILE_INFO, &info); } while (result < 0 && errno == EINTR);
    return result == 0 && info.status == 1;
}
