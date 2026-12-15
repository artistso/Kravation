#include "interop/native_fence_wait.h"
#include "interop/sync_file_wait.h"
#include <unistd.h>
#include <cassert>
#include <iostream>
#include <string>

int main() {
    std::string calls;
    int dupResult = 8, importResult = 1;
    bool gpuWait = true, cpuWaitResult = true;
    auto duplicate = [&](int fd) { assert(fd == 7); calls += 'D'; return dupResult; };
    auto import = [&](int fd) { assert(fd == 7); calls += 'I'; return importResult; };
    auto wait = [&](int sync) { assert(sync == 1); calls += 'W'; return gpuWait; };
    auto destroy = [&](int sync) { assert(sync == 1); calls += 'X'; };
    auto cpuWait = [&](int fd) { assert(fd == (dupResult < 0 ? 7 : 8)); calls += 'C'; return cpuWaitResult; };
    auto closeFd = [&](int fd) { calls += fd == 7 ? 'a' : (fd == 8 ? 'b' : '?'); };
    auto run = [&](int fd) { calls.clear(); return waitNativeFenceOrCpu(fd, 0, duplicate, import, wait, destroy, cpuWait, closeFd); };
    assert(run(-1) && calls.empty());
    assert(!run(-2) && calls.empty());
    assert(!run(-99) && calls.empty());
    assert(run(7) && calls == "DIWXb"); // imported fd transferred to EGL
    gpuWait = false;
    assert(run(7) && calls == "DIWXCb"); // EGL wait failed, CPU fallback
    cpuWaitResult = false;
    assert(!run(7) && calls == "DIWXCb");
    importResult = 0; cpuWaitResult = true;
    assert(run(7) && calls == "DIaCb"); // failed import retains original
    cpuWaitResult = false;
    assert(!run(7) && calls == "DIaCb");
    dupResult = -1; cpuWaitResult = true;
    assert(run(7) && calls == "DCa"); // no import without backup
    cpuWaitResult = false;
    assert(!run(7) && calls == "DCa");
    // A readable non-sync file and an invalid descriptor must never count as a
    // successfully completed GPU fence; readiness alone is not sufficient.
    int pipeFds[2]; assert(pipe(pipeFds) == 0);
    const char byte = 'x'; assert(write(pipeFds[1], &byte, 1) == 1);
    assert(!waitForSuccessfulSyncFile(pipeFds[0]));
    close(pipeFds[0]); close(pipeFds[1]);
    assert(!waitForSuccessfulSyncFile(pipeFds[0]));
    std::cout << "native fence wait fallback tests passed\n";
}
