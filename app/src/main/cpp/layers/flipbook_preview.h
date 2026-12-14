#pragma once
#include <cstdint>

// Transient composition only. The layer stack is ordered from earliest frame
// (bottom) to latest frame (top). No visibility or pixel data is persisted.
inline int flipbookOnionPreviousIndex(int selectedIndex, bool enabled) {
    return enabled && selectedIndex > 0 ? selectedIndex - 1 : -1;
}

inline bool flipbookLayerVisible(std::uint32_t isolatedId, std::uint32_t layerId,
                                 bool visible, std::uint32_t onionId = 0) {
    if (isolatedId == 0) return visible;
    return isolatedId == layerId || (onionId != 0 && onionId == layerId);
}

inline float flipbookLayerOpacity(std::uint32_t isolatedId, std::uint32_t layerId,
                                  float opacity, std::uint32_t onionId = 0) {
    return isolatedId != 0 && onionId != 0 && layerId == onionId && layerId != isolatedId
        ? opacity * 0.25f : opacity;
}
