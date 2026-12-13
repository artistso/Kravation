#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

struct RawStylusPoint {
    float x = 0.0f;
    float y = 0.0f;
    float pressure = 0.5f;
    float tilt = 0.0f;        // Altitude angle (radians)
    float orientation = 0.0f; // Azimuth angle (radians)
    float isPredicted = 0.0f; // 1 = ephemeral front-buffer nib, never stored
};

// Packed GPU instance (48 bytes, 16-byte aligned).
// vec4(posX, posY, radius, rotation)
// vec4(alpha, grainScale, grainOffsetX, grainOffsetY)
// vec4(isPredicted, pad, pad, pad)
struct alignas(16) BrushStampInstance {
    float posX = 0.f;
    float posY = 0.f;
    float radius = 1.f;
    float rotation = 0.f;
    float alpha = 1.f;
    float grainScale = 1.f;
    float grainOffsetX = 0.f;
    float grainOffsetY = 0.f;
    float isPredicted = 0.f;
    float pad0 = 0.f;
    float pad1 = 0.f;
    float pad2 = 0.f;
};
static_assert(sizeof(BrushStampInstance) == 48, "BrushStampInstance must be 48 bytes");

struct BrushPreset {
    float baseRadius = 18.0f;
    float spacingRatio = 0.10f;
    float grainScale = 1.0f;
    bool grainTexturizedMode = true; // true = canvas-locked; false = moves with the stamp
    bool followStrokeAngle = true;
    // Cubic Bezier Y control points. t = pressure.
    float pressureSizeCurve[4] = {0.15f, 0.40f, 0.75f, 1.0f};
    float pressureAlphaCurve[4] = {0.35f, 0.62f, 0.88f, 1.0f};
};

class StrokeInterpolator {
private:
    std::vector<RawStylusPoint> controlPoints_;
    float distanceRemainder_ = 0.0f;
    bool emittedAnyStamp_ = false;
    RawStylusPoint lastPoint_{};
    bool hasLastPoint_ = false;

    static float evalCubicBezier1D(float t, const float p[4]) {
        float tc = std::clamp(t, 0.0f, 1.0f);
        float u = 1.0f - tc;
        return u * u * u * p[0] +
               3.0f * u * u * tc * p[1] +
               3.0f * u * tc * tc * p[2] +
               tc * tc * tc * p[3];
    }

    // Centripetal Catmull-Rom knot interval, alpha = 0.5.
    // (dist^2)^0.25 == dist^0.5.
    static float getKnotInterval(const RawStylusPoint& a, const RawStylusPoint& b) {
        float dx = b.x - a.x;
        float dy = b.y - a.y;
        float distSq = dx * dx + dy * dy;
        return std::max(std::pow(distSq, 0.25f), 1e-4f);
    }

    static BrushStampInstance makeStamp(
        float x,
        float y,
        float pressure,
        float angle,
        const BrushPreset& preset,
        float isPredicted
    ) {
        float effectivePressure = std::clamp(pressure, 0.0f, 1.0f);
        float sizeFactor = std::max(0.05f, evalCubicBezier1D(effectivePressure, preset.pressureSizeCurve));
        float currentRadius = std::max(0.75f, preset.baseRadius * sizeFactor);

        BrushStampInstance inst{};
        inst.posX = x;
        inst.posY = y;
        inst.radius = currentRadius;
        inst.rotation = angle;
        inst.alpha = std::clamp(evalCubicBezier1D(effectivePressure, preset.pressureAlphaCurve), 0.0f, 1.0f);
        inst.grainScale = std::max(preset.grainScale, 0.05f);
        // Canvas-locked grain ignores the stamp; moving grain slides with it.
        inst.grainOffsetX = preset.grainTexturizedMode ? 0.0f : x * 0.002f;
        inst.grainOffsetY = preset.grainTexturizedMode ? 0.0f : y * 0.002f;
        inst.isPredicted = isPredicted;
        return inst;
    }

public:
    void reset() {
        controlPoints_.clear();
        distanceRemainder_ = 0.0f;
        emittedAnyStamp_ = false;
        hasLastPoint_ = false;
    }

    float distanceRemainder() const { return distanceRemainder_; }

    // Real samples only. Fractional distanceRemainder_ carries across batches
    // so slow ACTION_MOVE streams keep uniform stamp spacing.
    void appendPoints(
        const RawStylusPoint* newPts,
        size_t count,
        const BrushPreset& preset,
        std::vector<BrushStampInstance>& outStamps
    ) {
        for (size_t i = 0; i < count; ++i) {
            const RawStylusPoint& pt = newPts[i];
            lastPoint_ = pt;
            hasLastPoint_ = true;

            if (controlPoints_.empty()) {
                // A tap with no move still leaves ink on the down sample.
                outStamps.push_back(makeStamp(pt.x, pt.y, pt.pressure, pt.orientation, preset, pt.isPredicted));
                emittedAnyStamp_ = true;
                controlPoints_.push_back(pt);
            }
            controlPoints_.push_back(pt);

            while (controlPoints_.size() >= 4) {
                emitSegment(
                    controlPoints_[0],
                    controlPoints_[1],
                    controlPoints_[2],
                    controlPoints_[3],
                    preset,
                    pt.isPredicted,
                    outStamps
                );
                controlPoints_.erase(controlPoints_.begin());
            }
        }
    }

    // Duplicate the terminal control point so the last real segment flushes on ACTION_UP.
    void finishStroke(const BrushPreset& preset, std::vector<BrushStampInstance>& outStamps) {
        if (!hasLastPoint_) {
            reset();
            return;
        }
        if (controlPoints_.size() >= 2) {
            controlPoints_.push_back(lastPoint_);
            while (controlPoints_.size() >= 4) {
                emitSegment(
                    controlPoints_[0],
                    controlPoints_[1],
                    controlPoints_[2],
                    controlPoints_[3],
                    preset,
                    0.0f,
                    outStamps
                );
                controlPoints_.erase(controlPoints_.begin());
            }
        }
        if (!emittedAnyStamp_) {
            outStamps.push_back(makeStamp(
                lastPoint_.x,
                lastPoint_.y,
                lastPoint_.pressure,
                lastPoint_.orientation,
                preset,
                0.0f
            ));
        }
        reset();
    }

    // Ephemeral nib. Copies spline state so distanceRemainder_ of the real stroke is untouched
    // and nothing here can be committed into SharedStrokeSurface.
    void previewPredictedPoints(
        const RawStylusPoint* predictedPts,
        size_t count,
        const BrushPreset& preset,
        std::vector<BrushStampInstance>& outPredictedStamps
    ) const {
        if (count == 0 || !hasLastPoint_) {
            return;
        }
        const size_t before = outPredictedStamps.size();
        StrokeInterpolator scratch = *this;
        scratch.appendPoints(predictedPts, count, preset, outPredictedStamps);
        if (outPredictedStamps.size() == before) {
            const RawStylusPoint& tip = predictedPts[count - 1];
            outPredictedStamps.push_back(makeStamp(
                tip.x,
                tip.y,
                tip.pressure,
                preset.followStrokeAngle ? lastPoint_.orientation : tip.orientation,
                preset,
                1.0f
            ));
        }
        for (size_t i = before; i < outPredictedStamps.size(); ++i) {
            outPredictedStamps[i].isPredicted = 1.0f;
        }
    }

private:
    void emitSegment(
        const RawStylusPoint& p0,
        const RawStylusPoint& p1,
        const RawStylusPoint& p2,
        const RawStylusPoint& p3,
        const BrushPreset& preset,
        float isPredicted,
        std::vector<BrushStampInstance>& outStamps
    ) {
        float t0 = 0.0f;
        float t1 = t0 + getKnotInterval(p0, p1);
        float t2 = t1 + getKnotInterval(p1, p2);
        float t3 = t2 + getKnotInterval(p2, p3);

        float chordLen = std::hypot(p2.x - p1.x, p2.y - p1.y);
        int steps = std::max(1, static_cast<int>(std::ceil(chordLen / 2.0f)));

        float prevX = p1.x;
        float prevY = p1.y;

        auto lerpPt = [](float a, float b, float ta, float tb, float tv) {
            float denom = tb - ta;
            if (std::fabs(denom) < 1e-6f) return b;
            return ((tb - tv) * a + (tv - ta) * b) / denom;
        };

        for (int s = 1; s <= steps; ++s) {
            float u = static_cast<float>(s) / static_cast<float>(steps);
            float t = t1 + u * (t2 - t1);

            // Barry-Goldman pyramid, centripetal knots.
            float a1x = lerpPt(p0.x, p1.x, t0, t1, t);
            float a1y = lerpPt(p0.y, p1.y, t0, t1, t);
            float a2x = lerpPt(p1.x, p2.x, t1, t2, t);
            float a2y = lerpPt(p1.y, p2.y, t1, t2, t);
            float a3x = lerpPt(p2.x, p3.x, t2, t3, t);
            float a3y = lerpPt(p2.y, p3.y, t2, t3, t);

            float b1x = lerpPt(a1x, a2x, t0, t2, t);
            float b1y = lerpPt(a1y, a2y, t0, t2, t);
            float b2x = lerpPt(a2x, a3x, t1, t3, t);
            float b2y = lerpPt(a2y, a3y, t1, t3, t);

            float cx = lerpPt(b1x, b2x, t1, t2, t);
            float cy = lerpPt(b1y, b2y, t1, t2, t);

            float segDist = std::hypot(cx - prevX, cy - prevY);
            float rawPressure = p1.pressure + u * (p2.pressure - p1.pressure);
            float effectivePressure = std::clamp(rawPressure, 0.0f, 1.0f);
            float sizeFactor = std::max(0.05f, evalCubicBezier1D(effectivePressure, preset.pressureSizeCurve));
            float currentRadius = std::max(0.75f, preset.baseRadius * sizeFactor);
            float stepSpacing = std::max(1.0f, currentRadius * preset.spacingRatio);

            distanceRemainder_ += segDist;

            while (distanceRemainder_ >= stepSpacing) {
                float overshoot = distanceRemainder_ - stepSpacing;
                float frac = (segDist > 1e-5f) ? (1.0f - overshoot / segDist) : 1.0f;
                frac = std::clamp(frac, 0.0f, 1.0f);

                float stampX = prevX + frac * (cx - prevX);
                float stampY = prevY + frac * (cy - prevY);
                float angle = preset.followStrokeAngle
                    ? std::atan2(cy - prevY, cx - prevX)
                    : (p1.orientation + u * (p2.orientation - p1.orientation));

                BrushStampInstance inst{};
                inst.posX = stampX;
                inst.posY = stampY;
                inst.radius = currentRadius;
                inst.rotation = angle;
                inst.alpha = std::clamp(
                    evalCubicBezier1D(effectivePressure, preset.pressureAlphaCurve),
                    0.0f,
                    1.0f
                );
                inst.grainScale = std::max(preset.grainScale, 0.05f);
                inst.grainOffsetX = preset.grainTexturizedMode ? 0.0f : stampX * 0.002f;
                inst.grainOffsetY = preset.grainTexturizedMode ? 0.0f : stampY * 0.002f;
                inst.isPredicted = isPredicted;

                outStamps.push_back(inst);
                emittedAnyStamp_ = true;
                distanceRemainder_ -= stepSpacing;
            }

            prevX = cx;
            prevY = cy;
        }
    }
};
