#include "interop/shared_surface_retirement.h"
#include <cassert>
#include <string>

int main() {
    std::string calls;
    bool deviceComplete = true, fallbackComplete = true;
    auto run = [&] {
        calls.clear();
        return retireSharedSurfaceVulkanUsers(
            [&] { calls += 'D'; return deviceComplete; },
            [&] { calls += 'R'; return fallbackComplete; },
            [&] { calls += 'F'; });
    };
    assert(run() && calls == "DR");
    deviceComplete = false;
    assert(!run() && calls == "DF");
    deviceComplete = true; fallbackComplete = false;
    assert(!run() && calls == "DRF");
}
