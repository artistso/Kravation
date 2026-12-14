#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>

// Pure validation for an export snapshot; this does not lock the document.
// A caller must compare under the document mutex and reject every mismatch.
inline bool flipbookSequenceMatches(const std::vector<uint32_t>& actual,
                                    const std::vector<uint32_t>& expected,
                                    uint32_t activeFrame, uint32_t generation,
                                    uint32_t expectedGeneration) {
    return activeFrame != 0 && !expected.empty() && actual == expected && generation == expectedGeneration &&
        std::find(actual.begin(), actual.end(), activeFrame) != actual.end();
}
