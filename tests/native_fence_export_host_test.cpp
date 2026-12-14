#include "interop/native_fence_export.h"
#include <cassert>
#include <iostream>
#include <string>

int main() {
    std::string calls;
    int createResult = 1, duplicateResult = 19;
    auto create = [&] { calls += 'c'; return createResult; };
    auto flush = [&] { calls += 'f'; };
    auto duplicate = [&](int sync) { assert(sync == 1); calls += 'd'; return duplicateResult; };
    auto destroy = [&](int sync) { assert(sync == 1); calls += 'x'; };
    auto finish = [&] { calls += 'F'; };
    auto run = [&](bool available) {
        calls.clear(); return exportNativeFenceOrFinish(available, 0, create, flush, duplicate, destroy, finish);
    };
    assert(run(true) == 19 && calls == "cfdx"); // async native-fence path
    assert(run(false) == -1 && calls == "F"); // missing extension or display
    createResult = 0;
    assert(run(true) == -1 && calls == "cF"); // no sync object to destroy
    createResult = 1; duplicateResult = -1;
    assert(run(true) == -1 && calls == "cfdxF"); // fallback after failed fd export
    duplicateResult = 0; // zero is a valid file descriptor
    assert(run(true) == 0 && calls == "cfdx");
    duplicateResult = -2;
    assert(run(true) == -1 && calls == "cfdxF");
    std::cout << "native fence export fallback tests passed\n";
}
