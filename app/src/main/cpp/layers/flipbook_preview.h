#pragma once
#include <cstdint>

// Transient compositor isolation for the layer-backed flipbook. Zero disables
// isolation. It never changes the layer's persisted visibility.
inline bool flipbookLayerVisible(std::uint32_t isolatedId, std::uint32_t layerId, bool visible) {
    return isolatedId == 0 ? visible : isolatedId == layerId;
}
