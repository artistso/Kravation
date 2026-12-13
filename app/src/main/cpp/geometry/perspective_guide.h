#pragma once

#include "brush/brush_spline.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

enum class GuideMode : uint32_t {
    Off = 0,
    Ortho2D = 1,
    OnePoint = 2,
    TwoPoint = 3,
};

struct VanishingPoint {
    float x = 0.0f;
    float y = 0.0f;
    bool isInfiniteAxis = false; // True for vertical/horizontal 2D orthographic guides
    float axisDirX = 0.0f;
    float axisDirY = 1.0f;
};

class AssistedDrawingGuide {
public:
    GuideMode mode = GuideMode::Off;
    bool enabled = false;
    std::vector<VanishingPoint> vanishingPoints;

private:
    bool axisLocked_ = false;
    bool configured_ = false;
    float configuredWidth_ = 0.0f;
    float configuredHeight_ = 0.0f;
    RawStylusPoint anchorPt_{};
    float lockedDirX_ = 1.0f;
    float lockedDirY_ = 0.0f;

public:
    // Reapplying unchanged UI state must not reset an in-progress stroke.
    // Returns true only when the guide configuration actually changed.
    bool configure(GuideMode nextMode, float canvasW, float canvasH) {
        const float w = std::max(canvasW, 64.0f);
        const float h = std::max(canvasH, 64.0f);
        if (configured_ && mode == nextMode && configuredWidth_ == w && configuredHeight_ == h) {
            return false;
        }
        configured_ = true;
        configuredWidth_ = w;
        configuredHeight_ = h;
        mode = nextMode;
        enabled = (nextMode != GuideMode::Off);
        axisLocked_ = false;
        vanishingPoints.clear();
        const float horizonY = h * 0.45f;

        switch (nextMode) {
            case GuideMode::Off:
                break;
            case GuideMode::Ortho2D:
                vanishingPoints.push_back({0.0f, 0.0f, true, 1.0f, 0.0f});
                vanishingPoints.push_back({0.0f, 0.0f, true, 0.0f, 1.0f});
                break;
            case GuideMode::OnePoint:
                vanishingPoints.push_back({w * 0.5f, horizonY, false, 0.0f, 0.0f});
                vanishingPoints.push_back({0.0f, 0.0f, true, 1.0f, 0.0f});
                vanishingPoints.push_back({0.0f, 0.0f, true, 0.0f, 1.0f});
                break;
            case GuideMode::TwoPoint:
                vanishingPoints.push_back({w * 0.14f, horizonY, false, 0.0f, 0.0f});
                vanishingPoints.push_back({w * 0.86f, horizonY, false, 0.0f, 0.0f});
                vanishingPoints.push_back({0.0f, 0.0f, true, 0.0f, 1.0f});
                break;
        }
        return true;
    }

    void onStrokeStart(const RawStylusPoint& startPt) {
        axisLocked_ = false;
        anchorPt_ = startPt;
    }

    // Projects raw stylus point onto the locked perspective ray.
    RawStylusPoint constrainPoint(const RawStylusPoint& pt) {
        if (!enabled || vanishingPoints.empty()) return pt;

        const float dx = pt.x - anchorPt_.x;
        const float dy = pt.y - anchorPt_.y;
        const float dist = std::hypot(dx, dy);

        // Wait until stylus moves 18 canvas pixels to detect intended perspective axis.
        if (!axisLocked_) {
            if (dist < 18.0f) return anchorPt_;

            const float moveDirX = dx / dist;
            const float moveDirY = dy / dist;
            float bestAlignment = -1.0f;

            for (const auto& vp : vanishingPoints) {
                float candX = vp.axisDirX;
                float candY = vp.axisDirY;
                if (!vp.isInfiniteAxis) {
                    const float vx = vp.x - anchorPt_.x;
                    const float vy = vp.y - anchorPt_.y;
                    const float vLen = std::max(1e-4f, std::hypot(vx, vy));
                    candX = vx / vLen;
                    candY = vy / vLen;
                }
                const float align = std::abs(moveDirX * candX + moveDirY * candY);
                if (align > bestAlignment) {
                    bestAlignment = align;
                    lockedDirX_ = candX;
                    lockedDirY_ = candY;
                }
            }
            axisLocked_ = true;
        }

        const float projLen = dx * lockedDirX_ + dy * lockedDirY_;
        RawStylusPoint snapped = pt;
        snapped.x = anchorPt_.x + lockedDirX_ * projLen;
        snapped.y = anchorPt_.y + lockedDirY_ * projLen;
        return snapped;
    }

    bool isAxisLocked() const { return axisLocked_; }
};
