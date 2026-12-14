#include "interop/native_fence_import.h"
#include <cassert>
#include <iostream>
#include <string>

int main() {
    std::string calls;
    auto attempt = NativeFenceImportAttempt::Transferred;
    bool completed = true;
    auto import = [&](int fd) { assert(fd == 7 || fd == 0); calls += 'i'; return attempt; };
    auto cpu = [&](int fd) { assert(fd == 7 || fd == 0); calls += 'w'; return completed; };
    auto close = [&](int fd) { assert(fd == 7 || fd == 0); calls += 'c'; };
    auto run = [&](int fd) { calls.clear(); return importNativeFenceOrWait(fd, import, cpu, close); };
    assert(run(-1) == NativeFenceImport::AlreadyComplete && calls.empty());
    assert(run(-2) == NativeFenceImport::Failed && calls.empty());
    assert(run(7) == NativeFenceImport::SemaphoreWait && calls == "i");
    assert(run(0) == NativeFenceImport::SemaphoreWait && calls == "i");
    attempt = NativeFenceImportAttempt::RetryOnCpu;
    assert(run(7) == NativeFenceImport::AlreadyComplete && calls == "iwc");
    completed = false;
    assert(run(7) == NativeFenceImport::Failed && calls == "iwc");
    attempt = NativeFenceImportAttempt::Fatal;
    assert(run(7) == NativeFenceImport::Failed && calls == "ic");
    std::cout << "native fence import fallback tests passed\n";
}
