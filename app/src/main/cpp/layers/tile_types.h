#pragma once

// CPU-side contracts shared by the sparse-tile engine and host tests.
// Blend math matches app/src/main/shaders/tile_composite.comp (W3C premultiplied,
// sRGB pow(1/2.2) / pow(2.2) around non-Normal modes).

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

constexpr uint32_t TILE_SIZE = 256;
// 256 * 256 * 4 channels * 2 bytes (RGBA16F) = 524288 (512 KB)
constexpr size_t TILE_BYTE_SIZE = static_cast<size_t>(TILE_SIZE) * TILE_SIZE * 8u;
constexpr uint32_t TILES_PER_SLAB = 128;
constexpr size_t SLAB_BYTE_SIZE = TILE_BYTE_SIZE * TILES_PER_SLAB; // 64 MB
constexpr float kEmptyAlphaEpsilon = 1e-5f;
constexpr uint32_t kNoLayerId = 0xFFFFFFFFu;
constexpr int kMaxDocumentLayers = 24;

// Warm paper in premultiplied linear RGBA. Opaque, so rgb == unpremultiplied.
constexpr float kPaperR = 0.87f;
constexpr float kPaperG = 0.85f;
constexpr float kPaperB = 0.82f;
constexpr float kPaperA = 1.0f;

enum class BlendMode : uint32_t {
    Normal = 0,
    Multiply = 1,
    Screen = 2,
    Overlay = 3,
    ColorDodge = 4,
    ColorBurn = 5,
    LinearBurn = 6,
    Add = 7,
    SoftLight = 8,
    Count = 9,
};

struct TileCoord {
    int32_t tx = 0;
    int32_t ty = 0;
    bool operator==(const TileCoord& o) const { return tx == o.tx && ty == o.ty; }
};

struct TileCoordHash {
    size_t operator()(const TileCoord& c) const {
        return (static_cast<size_t>(static_cast<uint32_t>(c.tx)) << 32) |
               static_cast<size_t>(static_cast<uint32_t>(c.ty));
    }
};

struct TileRange {
    int32_t minTx = 0;
    int32_t minTy = 0;
    int32_t maxTx = -1;
    int32_t maxTy = -1;
    bool empty() const { return maxTx < minTx || maxTy < minTy; }
};

struct PixelAabb {
    float minX = 0.f;
    float minY = 0.f;
    float maxX = 0.f;
    float maxY = 0.f;
    bool valid = false;
};

struct Premul {
    float r = 0.f;
    float g = 0.f;
    float b = 0.f;
    float a = 0.f;
};

struct RamBudgets {
    size_t tilePoolBytes = SLAB_BYTE_SIZE;
    size_t undoBytes = 32ull << 20;
    uint32_t maxSlabs = 1;
};

inline size_t percentClamp(uint64_t avail, uint32_t percent, size_t lo, size_t hi) {
    if (percent == 0) {
        return lo;
    }
    if (avail > (UINT64_MAX / percent)) {
        avail = UINT64_MAX / percent;
    }
    uint64_t raw = (avail * percent) / 100ull;
    if (raw < lo) return lo;
    if (raw > hi) return hi;
    return static_cast<size_t>(raw);
}

// 35% of availMem for the tile pool, 15% for undo, clamped so a tiny
// availMem still gets one 64 MB slab and a 16 GB tablet doesn't run unbounded.
inline RamBudgets budgetsFromAvailMem(uint64_t availMem) {
    constexpr size_t kMinTile = SLAB_BYTE_SIZE;
    constexpr size_t kMaxTile = 4ull << 30;
    constexpr size_t kMinUndo = 32ull << 20;
    constexpr size_t kMaxUndo = 1536ull << 20; // 1.5 GB
    size_t tiles = percentClamp(availMem, 35, kMinTile, kMaxTile);
    size_t undo = percentClamp(availMem, 15, kMinUndo, kMaxUndo);
    uint32_t slabs = static_cast<uint32_t>(tiles / SLAB_BYTE_SIZE);
    if (slabs < 1u) slabs = 1u;
    RamBudgets out;
    out.tilePoolBytes = static_cast<size_t>(slabs) * SLAB_BYTE_SIZE;
    out.undoBytes = undo;
    out.maxSlabs = slabs;
    return out;
}

inline int32_t tileIndexForPixel(float pixel) {
    return static_cast<int32_t>(std::floor(pixel / static_cast<float>(TILE_SIZE)));
}

// Inclusive tile span of a pixel AABB, clamped to the canvas grid.
// A range that misses the canvas entirely is empty.
inline TileRange tileRangeForAabb(float minX, float minY, float maxX, float maxY, uint32_t canvasW, uint32_t canvasH) {
    TileRange range;
    if (canvasW == 0 || canvasH == 0 || !(maxX >= minX) || !(maxY >= minY)) {
        return range;
    }
    if (maxX < 0.f || maxY < 0.f || minX >= static_cast<float>(canvasW) || minY >= static_cast<float>(canvasH)) {
        return range;
    }
    int32_t gridX = static_cast<int32_t>((canvasW + TILE_SIZE - 1u) / TILE_SIZE);
    int32_t gridY = static_cast<int32_t>((canvasH + TILE_SIZE - 1u) / TILE_SIZE);
    int32_t maxGridX = std::max(gridX - 1, 0);
    int32_t maxGridY = std::max(gridY - 1, 0);
    int32_t minTx = tileIndexForPixel(minX);
    int32_t maxTx = tileIndexForPixel(maxX);
    int32_t minTy = tileIndexForPixel(minY);
    int32_t maxTy = tileIndexForPixel(maxY);
    if (maxTx < 0 || maxTy < 0 || minTx > maxGridX || minTy > maxGridY) {
        return range;
    }
    range.minTx = std::clamp(minTx, 0, maxGridX);
    range.maxTx = std::clamp(maxTx, 0, maxGridX);
    range.minTy = std::clamp(minTy, 0, maxGridY);
    range.maxTy = std::clamp(maxTy, 0, maxGridY);
    return range;
}

inline TileRange intersectTileRanges(TileRange a, int32_t minTx, int32_t minTy, int32_t maxTx, int32_t maxTy) {
    TileRange out;
    if (a.empty() || maxTx < minTx || maxTy < minTy) {
        return out;
    }
    out.minTx = std::max(a.minTx, minTx);
    out.minTy = std::max(a.minTy, minTy);
    out.maxTx = std::min(a.maxTx, maxTx);
    out.maxTy = std::min(a.maxTy, maxTy);
    if (out.empty()) {
        return {};
    }
    return out;
}

inline bool tileInRange(TileCoord coord, TileRange range) {
    if (range.empty()) return false;
    return coord.tx >= range.minTx && coord.tx <= range.maxTx &&
           coord.ty >= range.minTy && coord.ty <= range.maxTy;
}

// Stroke AABB padded by the max brush radius in the stamp list (spec).
// Defined here so host tests can build the same tile set the commit path uses.
struct StampAabbInput {
    float x;
    float y;
    float radius;
};

inline PixelAabb paddedStampAabb(const StampAabbInput* stamps, size_t count) {
    PixelAabb aabb;
    if (stamps == nullptr || count == 0) {
        return aabb;
    }
    float minX = 1e9f;
    float minY = 1e9f;
    float maxX = -1e9f;
    float maxY = -1e9f;
    float maxR = 0.f;
    for (size_t i = 0; i < count; ++i) {
        minX = std::min(minX, stamps[i].x);
        minY = std::min(minY, stamps[i].y);
        maxX = std::max(maxX, stamps[i].x);
        maxY = std::max(maxY, stamps[i].y);
        maxR = std::max(maxR, std::max(stamps[i].radius, 0.f));
    }
    aabb.minX = minX - maxR;
    aabb.minY = minY - maxR;
    aabb.maxX = maxX + maxR;
    aabb.maxY = maxY + maxR;
    aabb.valid = true;
    return aabb;
}

inline const char* blendModeName(BlendMode mode) {
    switch (mode) {
        case BlendMode::Normal: return "Normal";
        case BlendMode::Multiply: return "Multiply";
        case BlendMode::Screen: return "Screen";
        case BlendMode::Overlay: return "Overlay";
        case BlendMode::ColorDodge: return "Color Dodge";
        case BlendMode::ColorBurn: return "Color Burn";
        case BlendMode::LinearBurn: return "Linear Burn";
        case BlendMode::Add: return "Add";
        case BlendMode::SoftLight: return "Soft Light";
        case BlendMode::Count: return "Normal";
    }
    return "Normal";
}

inline BlendMode blendModeFromName(const char* name) {
    if (name == nullptr) {
        return BlendMode::Normal;
    }
    for (uint32_t i = 0; i < static_cast<uint32_t>(BlendMode::Count); ++i) {
        const auto mode = static_cast<BlendMode>(i);
        if (std::strcmp(blendModeName(mode), name) == 0) {
            return mode;
        }
    }
    return BlendMode::Normal;
}

// Round-to-nearest-even binary16. Used when an imported image becomes a tile.
inline uint16_t floatToHalf(float value) {
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    const uint32_t sign = (bits >> 16) & 0x8000u;
    int32_t exp = static_cast<int32_t>((bits >> 23) & 0xffu) - 127 + 15;
    uint32_t mant = bits & 0x7fffffu;
    if ((bits & 0x7fffffffu) == 0u) {
        return static_cast<uint16_t>(sign);
    }
    if (exp <= 0) {
        if (exp < -10) {
            return static_cast<uint16_t>(sign);
        }
        mant |= 0x800000u;
        const uint32_t shift = static_cast<uint32_t>(1 - exp);
        uint32_t halfMant = mant >> (shift + 13);
        const uint32_t roundBit = (mant >> (shift + 12)) & 1u;
        const uint32_t sticky = mant & ((1u << (shift + 12)) - 1u);
        if (roundBit != 0u && (sticky != 0u || (halfMant & 1u) != 0u)) {
            ++halfMant;
        }
        return static_cast<uint16_t>(sign | halfMant);
    }
    if (exp >= 31) {
        return static_cast<uint16_t>(sign | 0x7c00u);
    }
    uint16_t half = static_cast<uint16_t>(sign | (static_cast<uint32_t>(exp) << 10) | (mant >> 13));
    const uint32_t roundBit = (mant >> 12) & 1u;
    const uint32_t sticky = mant & 0xfffu;
    if (roundBit != 0u && (sticky != 0u || (half & 1u) != 0u)) {
        ++half;
    }
    return half;
}

inline float halfToFloat(uint16_t h) {
    uint32_t sign = static_cast<uint32_t>(h >> 15) & 1u;
    uint32_t exp = static_cast<uint32_t>(h >> 10) & 0x1fu;
    uint32_t mant = static_cast<uint32_t>(h) & 0x3ffu;
    uint32_t out = 0;
    if (exp == 0) {
        if (mant == 0) {
            out = sign << 31;
        } else {
            exp = 127u - 15u + 1u;
            while ((mant & 0x400u) == 0u) {
                mant <<= 1;
                --exp;
            }
            mant &= 0x3ffu;
            out = (sign << 31) | (exp << 23) | (mant << 13);
        }
    } else if (exp == 31u) {
        out = (sign << 31) | (0xffu << 23) | (mant << 13);
    } else {
        uint32_t biased = exp + (127u - 15u);
        out = (sign << 31) | (biased << 23) | (mant << 13);
    }
    float f = 0.f;
    std::memcpy(&f, &out, sizeof(f));
    return f;
}

// True when any pixel alpha is >= 1e-5. Empty tiles are pruned.
inline bool rgba16fTileHasPaint(const void* rgba16f, size_t bytes) {
    if (rgba16f == nullptr || bytes < 8) {
        return false;
    }
    const auto* raw = static_cast<const uint8_t*>(rgba16f);
    size_t pixels = bytes / 8u;
    for (size_t i = 0; i < pixels; ++i) {
        uint16_t alpha = 0;
        std::memcpy(&alpha, raw + i * 8u + 6u, sizeof(alpha));
        if (halfToFloat(alpha) >= kEmptyAlphaEpsilon) {
            return true;
        }
    }
    return false;
}

inline bool tileExistsAfterCommit(const void* rgba16f, size_t bytes) {
    return rgba16fTileHasPaint(rgba16f, bytes);
}

struct Rgb {
    float r = 0.f;
    float g = 0.f;
    float b = 0.f;
};

inline float clampf(float v, float lo, float hi) {
    return std::max(lo, std::min(hi, v));
}

inline Rgb toSrgb(Rgb c) {
    auto ch = [](float v) { return std::pow(std::max(v, 0.f), 1.f / 2.2f); };
    return {ch(c.r), ch(c.g), ch(c.b)};
}

inline Rgb toLinear(Rgb c) {
    auto ch = [](float v) { return std::pow(std::max(v, 0.f), 2.2f); };
    return {ch(c.r), ch(c.g), ch(c.b)};
}

inline float overlayChannel(float base, float blend) {
    if (base < 0.5f) {
        return 2.f * base * blend;
    }
    return 1.f - 2.f * (1.f - base) * (1.f - blend);
}

inline float softLightChannel(float base, float blend) {
    float d = (base <= 0.25f)
        ? (((16.f * base - 12.f) * base + 4.f) * base)
        : std::sqrt(std::max(base, 0.f));
    if (blend < 0.5f) {
        return base - (1.f - 2.f * blend) * base * (1.f - base);
    }
    return base + (2.f * blend - 1.f) * (d - base);
}

inline Rgb evaluateBlendRgb(BlendMode mode, Rgb base, Rgb src) {
    auto map3 = [](float (*fn)(float, float), Rgb b, Rgb s) {
        return Rgb{fn(b.r, s.r), fn(b.g, s.g), fn(b.b, s.b)};
    };
    switch (mode) {
        case BlendMode::Multiply:
            return {base.r * src.r, base.g * src.g, base.b * src.b};
        case BlendMode::Screen:
            return {
                1.f - (1.f - base.r) * (1.f - src.r),
                1.f - (1.f - base.g) * (1.f - src.g),
                1.f - (1.f - base.b) * (1.f - src.b),
            };
        case BlendMode::Overlay:
            return map3(overlayChannel, base, src);
        case BlendMode::ColorDodge:
            return {
                std::min(1.f, base.r / std::max(1e-4f, 1.f - src.r)),
                std::min(1.f, base.g / std::max(1e-4f, 1.f - src.g)),
                std::min(1.f, base.b / std::max(1e-4f, 1.f - src.b)),
            };
        case BlendMode::ColorBurn:
            return {
                1.f - std::min(1.f, (1.f - base.r) / std::max(1e-4f, src.r)),
                1.f - std::min(1.f, (1.f - base.g) / std::max(1e-4f, src.g)),
                1.f - std::min(1.f, (1.f - base.b) / std::max(1e-4f, src.b)),
            };
        case BlendMode::LinearBurn:
            return {
                std::max(0.f, base.r + src.r - 1.f),
                std::max(0.f, base.g + src.g - 1.f),
                std::max(0.f, base.b + src.b - 1.f),
            };
        case BlendMode::Add:
            return {base.r + src.r, base.g + src.g, base.b + src.b};
        case BlendMode::SoftLight:
            return map3(softLightChannel, base, src);
        case BlendMode::Normal:
        case BlendMode::Count:
        default:
            return src;
    }
}

inline Premul sourceOver(Premul src, Premul dst) {
    float inv = 1.f - src.a;
    return {
        src.r + dst.r * inv,
        src.g + dst.g * inv,
        src.b + dst.b * inv,
        src.a + dst.a * inv,
    };
}

// Alpha Lock lives in stroke commit: strokePremul *= existingTile.a, then source-over.
inline Premul applyStrokeCommit(Premul existing, Premul stroke, bool alphaLock) {
    if (alphaLock) {
        stroke.r *= existing.a;
        stroke.g *= existing.a;
        stroke.b *= existing.a;
        stroke.a *= existing.a;
    }
    return sourceOver(stroke, existing);
}

inline Premul blendLayerOnto(Premul accum, Premul srcPremul, BlendMode mode) {
    if (srcPremul.a <= kEmptyAlphaEpsilon) {
        return accum;
    }
    if (mode == BlendMode::Normal) {
        return sourceOver(srcPremul, accum);
    }
    Rgb baseLinear = (accum.a > kEmptyAlphaEpsilon)
        ? Rgb{accum.r / accum.a, accum.g / accum.a, accum.b / accum.a}
        : Rgb{};
    Rgb srcLinear{srcPremul.r / srcPremul.a, srcPremul.g / srcPremul.a, srcPremul.b / srcPremul.a};
    Rgb blended = toLinear(evaluateBlendRgb(mode, toSrgb(baseLinear), toSrgb(srcLinear)));
    float outA = srcPremul.a + accum.a * (1.f - srcPremul.a);
    float inv = 1.f - srcPremul.a;
    Premul out;
    out.r = srcPremul.a * (1.f - accum.a) * srcLinear.r + srcPremul.a * accum.a * blended.r + inv * accum.r;
    out.g = srcPremul.a * (1.f - accum.a) * srcLinear.g + srcPremul.a * accum.a * blended.g + inv * accum.g;
    out.b = srcPremul.a * (1.f - accum.a) * srcLinear.b + srcPremul.a * accum.a * blended.b + inv * accum.b;
    out.a = outA;
    return out;
}

struct StackLayerInfo {
    bool visible = true;
    bool clippingMask = false;
    bool hasTile = false;
    bool hasMask = false;
    bool maskHasTile = false;
    float opacity = 1.f;
};

// Sparse clipping: a base layer with no tile at (tx, ty) is alpha 0 across
// the tile, so every clipping layer directly above it is skipped.
// An empty non-clipping base still resets the clip boundary.
inline std::vector<int> selectLayersForTile(const std::vector<StackLayerInfo>& layers) {
    std::vector<int> selected;
    bool baseReady = false;
    for (int i = 0; i < static_cast<int>(layers.size()); ++i) {
        const StackLayerInfo& layer = layers[static_cast<size_t>(i)];
        if (!layer.visible || layer.opacity <= kEmptyAlphaEpsilon) {
            continue;
        }
        const bool maskedOff = layer.hasMask && !layer.maskHasTile;
        if (!layer.clippingMask) {
            if (!layer.hasTile || maskedOff) {
                baseReady = false;
                continue;
            }
            baseReady = true;
            selected.push_back(i);
        } else if (baseReady && layer.hasTile && !maskedOff) {
            selected.push_back(i);
        }
    }
    return selected;
}

struct CompositePixelLayer {
    Premul color{};
    BlendMode mode = BlendMode::Normal;
    float opacity = 1.f;
    bool visible = true;
    bool clippingMask = false;
    float mask = 1.f;
};

// Single-pixel reference of tile_composite.comp, including clip + opacity + mask.
inline Premul compositePixel(Premul background, const std::vector<CompositePixelLayer>& layersBottomToTop) {
    Premul accum = background;
    float clipBaseAlpha = 0.f;
    for (const CompositePixelLayer& layer : layersBottomToTop) {
        if (!layer.visible) {
            continue;
        }
        Premul src = layer.color;
        src.r *= layer.mask * layer.opacity;
        src.g *= layer.mask * layer.opacity;
        src.b *= layer.mask * layer.opacity;
        src.a *= layer.mask * layer.opacity;
        if (!layer.clippingMask) {
            clipBaseAlpha = src.a;
        } else {
            src.r *= clipBaseAlpha;
            src.g *= clipBaseAlpha;
            src.b *= clipBaseAlpha;
            src.a *= clipBaseAlpha;
        }
        accum = blendLayerOnto(accum, src, layer.mode);
    }
    return accum;
}
