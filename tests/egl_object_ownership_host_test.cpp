#include "interop/egl_object_ownership.h"
#include <cassert>

int main() {
    constexpr int none = 0;
    assert(ownsCurrentGlContext(1, 2, 1, 2, none, none));
    assert(!ownsCurrentGlContext(1, 2, 3, 2, none, none));
    assert(!ownsCurrentGlContext(1, 2, 1, 3, none, none));
    assert(!ownsCurrentGlContext(1, 2, 0, 0, none, none));
    assert(!ownsCurrentGlContext(0, 0, 0, 0, none, none));
    assert(!ownsCurrentGlContext(0, 2, 0, 2, none, none));
    assert(!ownsCurrentGlContext(1, 0, 1, 0, none, none));
    assert(ownsCurrentEglDisplay(2, 2, none));
    assert(!ownsCurrentEglDisplay(2, 3, none));
    assert(!ownsCurrentEglDisplay(0, 0, none));
}
