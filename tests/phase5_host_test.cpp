#include "geometry/perspective_guide.h"
#include "geometry/quickshape_recognizer.h"
#include "liquify/liquify_engine.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>

namespace {

constexpr float kPi = 3.14159265358979323846f;

void testQuickShapeLine() {
    std::vector<RawStylusPoint> pts;
    for (int i = 0; i <= 24; ++i) {
        const float t = static_cast<float>(i) / 24.0f;
        pts.push_back({100.0f + t * 300.0f, 200.0f + t * 120.0f + std::sin(t * 6.0f) * 1.5f, 0.7f});
    }
    QuickShapeResult res = QuickShapeRecognizer::recognize(pts);
    assert(res.type == QuickShapeType::Line);
    assert(res.controlNodes.size() == 2);

    QuickShapeRecognizer::updateDraggedHandle(res, 500.0f, 400.0f);
    assert(std::abs(res.controlNodes[1].x - 500.0f) < 1e-3f);
    assert(std::abs(res.controlNodes[1].y - 400.0f) < 1e-3f);

    BrushPreset preset{};
    std::vector<BrushStampInstance> stamps;
    QuickShapeRecognizer::tessellateQuickShapeStamps(res, preset, stamps);
    assert(stamps.size() > 20);
}

void testQuickShapeCircle() {
    std::vector<RawStylusPoint> pts;
    const float cx = 400.0f, cy = 350.0f, r = 120.0f;
    for (int i = 0; i <= 48; ++i) {
        const float theta = 2.0f * kPi * (static_cast<float>(i) / 48.0f);
        pts.push_back({cx + r * std::cos(theta), cy + r * std::sin(theta), 0.6f});
    }
    QuickShapeResult res = QuickShapeRecognizer::recognize(pts);
    assert(res.type == QuickShapeType::Ellipse);
    assert(std::abs(res.centerX - cx) < 6.0f);
    assert(std::abs(res.centerY - cy) < 6.0f);
    assert(std::abs(res.radiusX - res.radiusY) < 1e-3f); // Snapped to perfect circle
    assert(std::abs(res.radiusX - r) < 10.0f);

    BrushPreset preset{};
    std::vector<BrushStampInstance> stamps;
    QuickShapeRecognizer::tessellateQuickShapeStamps(res, preset, stamps);
    assert(stamps.size() > 40);
}

void testQuickShapeTriangleAndQuad() {
    // Triangle
    auto sampleEdge = [](std::vector<RawStylusPoint>& dst, float x0, float y0, float x1, float y1, int n) {
        for (int i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(n);
            dst.push_back({x0 + (x1 - x0) * t, y0 + (y1 - y0) * t, 0.8f});
        }
    };
    std::vector<RawStylusPoint> tri;
    sampleEdge(tri, 200.f, 100.f, 380.f, 350.f, 12);
    sampleEdge(tri, 380.f, 350.f, 80.f, 350.f, 12);
    sampleEdge(tri, 80.f, 350.f, 200.f, 100.f, 12);
    tri.push_back({200.f, 100.f, 0.8f});
    QuickShapeResult triRes = QuickShapeRecognizer::recognize(tri);
    assert(triRes.type == QuickShapeType::Triangle);
    assert(triRes.controlNodes.size() == 3);

    // Quad
    std::vector<RawStylusPoint> quad;
    sampleEdge(quad, 100.f, 100.f, 400.f, 100.f, 10);
    sampleEdge(quad, 400.f, 100.f, 400.f, 300.f, 10);
    sampleEdge(quad, 400.f, 300.f, 100.f, 300.f, 10);
    sampleEdge(quad, 100.f, 300.f, 100.f, 100.f, 10);
    quad.push_back({100.f, 100.f, 0.8f});
    QuickShapeResult quadRes = QuickShapeRecognizer::recognize(quad);
    assert(quadRes.type == QuickShapeType::Quad);
    assert(quadRes.controlNodes.size() == 4);
}

void testQuickShapeArc() {
    std::vector<RawStylusPoint> arc;
    const float cx = 300.f, cy = 300.f, r = 150.f;
    for (int i = 0; i <= 24; ++i) {
        const float ang = -0.2f + (kPi * 0.75f) * (static_cast<float>(i) / 24.0f);
        arc.push_back({cx + r * std::cos(ang), cy + r * std::sin(ang), 0.75f});
    }
    QuickShapeResult res = QuickShapeRecognizer::recognize(arc);
    assert(res.type == QuickShapeType::Arc);
    assert(std::abs(res.radiusX - r) < 8.0f);

    BrushPreset preset{};
    std::vector<BrushStampInstance> stamps;
    QuickShapeRecognizer::tessellateQuickShapeStamps(res, preset, stamps);
    assert(stamps.size() > 20);
}

void testPerspectiveGuide() {
    AssistedDrawingGuide guide;
    guide.configure(GuideMode::OnePoint, 1000.0f, 1000.0f);
    assert(guide.enabled);
    assert(guide.vanishingPoints.size() == 3);

    RawStylusPoint start{100.0f, 850.0f, 0.5f};
    guide.onStrokeStart(start);
    // Point within 18px lock radius stays anchored
    RawStylusPoint near = guide.constrainPoint({105.0f, 845.0f, 0.5f});
    assert(!guide.isAxisLocked());
    assert(std::abs(near.x - start.x) < 1e-3f && std::abs(near.y - start.y) < 1e-3f);

    // Move along horizontal axis -> locks to horizontal
    RawStylusPoint horiz = guide.constrainPoint({160.0f, 853.0f, 0.5f});
    assert(guide.isAxisLocked());
    assert(std::abs(horiz.y - start.y) < 1e-3f);
    assert(horiz.x > 150.0f);

    // Repeated UI updates must not clear an active direction lock or rebuild
    // identical guide state. A real mode or canvas-size change must rebuild it.
    assert(!guide.configure(GuideMode::OnePoint, 1000.0f, 1000.0f));
    assert(guide.isAxisLocked());
    RawStylusPoint afterUpdate = guide.constrainPoint({180.0f, 940.0f, 0.5f});
    assert(std::abs(afterUpdate.y - start.y) < 1e-3f);
    assert(guide.configure(GuideMode::OnePoint, 1200.0f, 1000.0f));
    assert(!guide.isAxisLocked());
    assert(std::abs(guide.vanishingPoints[0].x - 600.0f) < 1e-3f);
    assert(!guide.configure(GuideMode::OnePoint, 1200.0f, 1000.0f));
    assert(guide.configure(GuideMode::Off, 1200.0f, 1000.0f));
    assert(!guide.enabled && guide.vanishingPoints.empty());
}

void testLiquifyMeshGrid() {
    LiquifyMeshGrid grid;
    grid.initialize(0.0f, 0.0f, 1024.0f, 1024.0f, 32.0f);
    assert(grid.cols >= 32 && grid.rows >= 32);
    assert(!grid.hasDisplacement());

    // Push right at center
    grid.applyBrushStep(LiquifyMode::Push, 512.0f, 512.0f, 40.0f, 0.0f, 160.0f, 0.8f, 0.0f);
    assert(grid.hasDisplacement());

    // Verify center vertex moved +X
    const LiquifyVertex& mid = grid.vertices[(grid.rows / 2) * grid.cols + (grid.cols / 2)];
    assert(mid.currentX > mid.restX + 5.0f);

    // Reconstruct pulls back toward rest
    const float beforeRecon = mid.currentX - mid.restX;
    grid.applyBrushStep(LiquifyMode::Reconstruct, 512.0f, 512.0f, 0.0f, 0.0f, 160.0f, 1.0f, 0.0f);
    assert((mid.currentX - mid.restX) < beforeRecon);

    // Pack displacement buffer
    std::vector<float> packed;
    grid.packDisplacementRg32f(packed);
    assert(packed.size() == grid.vertices.size() * 2u);

    // Reset clears all displacement
    grid.reset();
    assert(!grid.hasDisplacement());
}

} // namespace

int main() {
    testQuickShapeLine();
    testQuickShapeCircle();
    testQuickShapeTriangleAndQuad();
    testQuickShapeArc();
    testPerspectiveGuide();
    testLiquifyMeshGrid();
    std::printf("phase5_host_test PASSED\n");
    return 0;
}
