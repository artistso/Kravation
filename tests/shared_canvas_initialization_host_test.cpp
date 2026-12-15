#include "interop/shared_canvas_initialization.h"
#include <cassert>
#include <iostream>
#include <string>

int main() {
    std::string calls;
    int glFd = 7, vkFd = 9;
    bool waitResult = true;
    auto run = [&] {
        calls.clear();
        return initializeSharedCanvas(-2,
            [&] { calls += 'E'; return glFd; },
            [&](int fd) { assert(fd == glFd); calls += 'C'; return vkFd; },
            [&](int fd) { assert(fd == vkFd); calls += 'W'; return waitResult; },
            [&] { calls += 'F'; });
    };
    assert(run() && calls == "ECW");
    glFd = -1; vkFd = -1; // both producer paths already completed synchronously
    assert(run() && calls == "ECW");
    glFd = 0; vkFd = -2; // fd zero is valid; clear consumes it on failure
    assert(!run() && calls == "ECF");
    glFd = 3; vkFd = 5; waitResult = false;
    assert(!run() && calls == "ECWF");
    std::cout << "shared canvas initialization handoff tests passed\n";
}
