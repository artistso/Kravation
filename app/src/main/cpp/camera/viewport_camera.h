#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

// Visible 256x256 tile span in canvas space. Phase 3's sparse-tile compositor
// skips every tile outside this range.
struct TileBounds {
    int32_t minTx = 0;
    int32_t minTy = 0;
    int32_t maxTx = 0;
    int32_t maxTy = 0;
};

// GL window scissor (origin at the bottom-left of the framebuffer).
struct GlScissor {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    bool valid = false;
};

inline void buildOrthoMatrix(float outM[16], float left, float right, float bottom, float top) {
    for (int i = 0; i < 16; ++i) outM[i] = 0.f;
    float rl = right - left;
    float tb = top - bottom;
    if (std::fabs(rl) < 1e-5f || std::fabs(tb) < 1e-5f) {
        outM[0] = 1.f;
        outM[5] = 1.f;
        outM[10] = 1.f;
        outM[15] = 1.f;
        return;
    }
    outM[0] = 2.f / rl;
    outM[5] = 2.f / tb;
    outM[10] = -1.f;
    outM[12] = -(right + left) / rl;
    outM[13] = -(top + bottom) / tb;
    outM[15] = 1.f;
}

inline void multiplyMat4(float out[16], const float a[16], const float b[16]) {
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            out[col * 4 + row] =
                a[0 * 4 + row] * b[col * 4 + 0] +
                a[1 * 4 + row] * b[col * 4 + 1] +
                a[2 * 4 + row] * b[col * 4 + 2] +
                a[3 * 4 + row] * b[col * 4 + 3];
        }
    }
}

inline void transformPointMat4(const float m[16], float x, float y, float& ox, float& oy) {
    ox = m[0] * x + m[4] * y + m[12];
    oy = m[1] * x + m[5] * y + m[13];
}

// 2D affine camera. Kotlin owns the gesture state and uploads the 3x3
// Android Matrix values (row-major, MSCALE_X at index 0).
class ViewportCamera {
public:
    // Android 3x3 Matrix indices:
    // [MSCALE_X=0, MSKEW_X=1, MTRANS_X=2, MSKEW_Y=3, MSCALE_Y=4, MTRANS_Y=5]
    std::array<float, 9> canvasToScreen{1.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f};
    std::array<float, 9> screenToCanvas{1.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f};

    float viewWidth = 1.f;
    float viewHeight = 1.f;
    float canvasWidth = 1.f;
    float canvasHeight = 1.f;

    std::array<float, 16> glesViewProj{};
    std::array<float, 16> vulkanViewProj{};
    TileBounds visibleTiles{};

    void setViewport(
        const float canvasToScreen9[9],
        const float screenToCanvas9[9],
        float viewW,
        float viewH,
        float canvasW,
        float canvasH
    ) {
        for (int i = 0; i < 9; ++i) {
            canvasToScreen[static_cast<size_t>(i)] = canvasToScreen9[i];
            screenToCanvas[static_cast<size_t>(i)] = screenToCanvas9[i];
        }
        viewWidth = std::max(viewW, 1.f);
        viewHeight = std::max(viewH, 1.f);
        canvasWidth = std::max(canvasW, 1.f);
        canvasHeight = std::max(canvasH, 1.f);
        glesViewProj = buildViewProjMatrix(viewWidth, viewHeight, false);
        vulkanViewProj = buildViewProjMatrix(viewWidth, viewHeight, true);
        visibleTiles = computeVisibleTileRange(
            viewWidth,
            viewHeight,
            static_cast<uint32_t>(canvasWidth),
            static_cast<uint32_t>(canvasHeight),
            256u
        );
    }

    float currentScale() const {
        float sx = canvasToScreen[0];
        float shy = canvasToScreen[3];
        return std::sqrt(sx * sx + shy * shy);
    }

    // Column-major 4x4 mapping canvas pixels -> NDC [-1, 1].
    // OpenGL ES NDC Y is up; Vulkan NDC Y for a top-left viewport is down.
    std::array<float, 16> buildViewProjMatrix(
        float viewportWidth,
        float viewportHeight,
        bool isVulkanNDC
    ) const {
        float sx = canvasToScreen[0];
        float shx = canvasToScreen[1];
        float tx = canvasToScreen[2];
        float shy = canvasToScreen[3];
        float sy = canvasToScreen[4];
        float ty = canvasToScreen[5];

        float safeW = std::max(viewportWidth, 1.f);
        float safeH = std::max(viewportHeight, 1.f);
        float ndcScaleX = 2.0f / safeW;
        float ndcScaleY = isVulkanNDC ? (2.0f / safeH) : (-2.0f / safeH);
        float ndcTransX = -1.0f;
        float ndcTransY = isVulkanNDC ? -1.0f : 1.0f;

        return {
            sx * ndcScaleX, shy * ndcScaleY, 0.0f, 0.0f,
            shx * ndcScaleX, sy * ndcScaleY, 0.0f, 0.0f,
            0.0f, 0.0f, 1.0f, 0.0f,
            tx * ndcScaleX + ndcTransX, ty * ndcScaleY + ndcTransY, 0.0f, 1.0f
        };
    }

    // Projects the 4 screen corners into canvas space and returns the tight
    // AABB of visible 256x256 tiles. Off-screen tiles are never indexed.
    TileBounds computeVisibleTileRange(
        float viewportWidth,
        float viewportHeight,
        uint32_t canvasW,
        uint32_t canvasH,
        uint32_t tileSize = 256
    ) const {
        if (canvasW == 0 || canvasH == 0 || tileSize == 0) {
            return {};
        }

        const float cornersX[4] = {0.0f, viewportWidth, 0.0f, viewportWidth};
        const float cornersY[4] = {0.0f, 0.0f, viewportHeight, viewportHeight};

        float minX = 1e9f;
        float minY = 1e9f;
        float maxX = -1e9f;
        float maxY = -1e9f;
        for (int i = 0; i < 4; ++i) {
            float cx = screenToCanvas[0] * cornersX[i] +
                       screenToCanvas[1] * cornersY[i] +
                       screenToCanvas[2];
            float cy = screenToCanvas[3] * cornersX[i] +
                       screenToCanvas[4] * cornersY[i] +
                       screenToCanvas[5];
            minX = std::min(minX, cx);
            minY = std::min(minY, cy);
            maxX = std::max(maxX, cx);
            maxY = std::max(maxY, cy);
        }

        int32_t tilesX = static_cast<int32_t>((canvasW + tileSize - 1u) / tileSize);
        int32_t tilesY = static_cast<int32_t>((canvasH + tileSize - 1u) / tileSize);
        int32_t maxGridX = std::max(tilesX - 1, 0);
        int32_t maxGridY = std::max(tilesY - 1, 0);

        auto tileIndex = [tileSize](float pixel) {
            return static_cast<int32_t>(std::floor(pixel / static_cast<float>(tileSize)));
        };

        return {
            std::clamp(tileIndex(minX), 0, maxGridX),
            std::clamp(tileIndex(minY), 0, maxGridY),
            std::clamp(tileIndex(maxX), 0, maxGridX),
            std::clamp(tileIndex(maxY), 0, maxGridY)
        };
    }

    // Column-major canvas-pixel -> screen-pixel matrix from the Android 3x3.
    void writeCanvasToScreenMat4(float out[16]) const {
        float sx = canvasToScreen[0];
        float shx = canvasToScreen[1];
        float tx = canvasToScreen[2];
        float shy = canvasToScreen[3];
        float sy = canvasToScreen[4];
        float ty = canvasToScreen[5];
        out[0] = sx;  out[1] = shy; out[2] = 0.f; out[3] = 0.f;
        out[4] = shx; out[5] = sy;  out[6] = 0.f; out[7] = 0.f;
        out[8] = 0.f; out[9] = 0.f; out[10] = 1.f; out[11] = 0.f;
        out[12] = tx; out[13] = ty; out[14] = 0.f; out[15] = 1.f;
    }

    // MVP used by the GL front buffer and the multi-buffered canvas blit.
    // mvp = ortho(buffer pixels, Y up) * viewToBuffer * canvasToScreen.
    // When the camera and the GLFrontBufferedRenderer transform are identity,
    // this matches the Phase 1 ortho path.
    void buildPresentationMvp(
        float outMvp[16],
        float bufferWidth,
        float bufferHeight,
        const float viewToBuffer[16]
    ) const {
        float canvasToScreen4[16];
        writeCanvasToScreenMat4(canvasToScreen4);

        float toBuffer[16];
        multiplyMat4(toBuffer, viewToBuffer, canvasToScreen4);

        float ortho[16];
        buildOrthoMatrix(ortho, 0.f, bufferWidth, 0.f, bufferHeight);
        multiplyMat4(outMvp, ortho, toBuffer);
    }
};

// Tight GL scissor around a canvas-space AABB. Predicted nibs are clipped to
// this rect so they cannot paint the persistent stroke surface outside the nib,
// and the next front-buffer rebuild drops them.
inline GlScissor canvasAabbToGlScissor(
    float minX,
    float minY,
    float maxX,
    float maxY,
    const float canvasToScreen[9],
    const float viewToBuffer[16],
    float viewHeight,
    int bufferWidth,
    int bufferHeight
) {
    GlScissor scissor;
    if (bufferWidth <= 0 || bufferHeight <= 0) {
        return scissor;
    }

    const float canvasX[4] = {minX, maxX, minX, maxX};
    const float canvasY[4] = {minY, minY, maxY, maxY};

    float minBx = 1e9f;
    float minBy = 1e9f;
    float maxBx = -1e9f;
    float maxBy = -1e9f;
    for (int i = 0; i < 4; ++i) {
        float sx = canvasToScreen[0] * canvasX[i] + canvasToScreen[1] * canvasY[i] + canvasToScreen[2];
        float sy = canvasToScreen[3] * canvasX[i] + canvasToScreen[4] * canvasY[i] + canvasToScreen[5];
        float bx = 0.f;
        float by = 0.f;
        transformPointMat4(viewToBuffer, sx, sy, bx, by);
        minBx = std::min(minBx, bx);
        minBy = std::min(minBy, by);
        maxBx = std::max(maxBx, bx);
        maxBy = std::max(maxBy, by);
    }

    // Screen Y grows downward. If the buffer transform preserves that, GL's
    // bottom-left scissor origin needs a flip. A Y-flip transform does not.
    float topBx = 0.f;
    float topBy = 0.f;
    float botBx = 0.f;
    float botBy = 0.f;
    transformPointMat4(viewToBuffer, 0.f, 0.f, topBx, topBy);
    transformPointMat4(viewToBuffer, 0.f, viewHeight, botBx, botBy);
    const bool bufferYGrowsUp = topBy > botBy;

    int rawX = static_cast<int>(std::floor(minBx)) - 2;
    int rawRight = static_cast<int>(std::ceil(maxBx)) + 2;
    int rawY = 0;
    int rawTop = 0;
    if (bufferYGrowsUp) {
        rawY = static_cast<int>(std::floor(minBy)) - 2;
        rawTop = static_cast<int>(std::ceil(maxBy)) + 2;
    } else {
        rawY = static_cast<int>(std::floor(static_cast<float>(bufferHeight) - maxBy)) - 2;
        rawTop = static_cast<int>(std::ceil(static_cast<float>(bufferHeight) - minBy)) + 2;
    }

    int x0 = std::clamp(rawX, 0, bufferWidth);
    int x1 = std::clamp(rawRight, 0, bufferWidth);
    int y0 = std::clamp(rawY, 0, bufferHeight);
    int y1 = std::clamp(rawTop, 0, bufferHeight);
    if (x1 <= x0 || y1 <= y0) {
        return scissor;
    }
    scissor.x = x0;
    scissor.y = y0;
    scissor.width = x1 - x0;
    scissor.height = y1 - y0;
    scissor.valid = true;
    return scissor;
}
