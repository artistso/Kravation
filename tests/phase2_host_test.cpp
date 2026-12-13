#include "brush/brush_spline.h"
#include "camera/viewport_camera.h"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <vector>

namespace {

int gFailures = 0;

void expect(bool cond, const char* message) {
    if (!cond) {
        std::cerr << "FAIL: " << message << "\n";
        ++gFailures;
    }
}

void expectNear(float actual, float expected, float eps, const char* message) {
    if (std::fabs(actual - expected) > eps) {
        std::cerr << "FAIL: " << message << " actual=" << actual << " expected=" << expected << "\n";
        ++gFailures;
    }
}

BrushPreset testPreset() {
    BrushPreset preset;
    preset.baseRadius = 20.0f;
    preset.spacingRatio = 0.25f;
    preset.grainScale = 1.5f;
    preset.grainTexturizedMode = true;
    preset.followStrokeAngle = true;
    preset.pressureSizeCurve[0] = 0.0f;
    preset.pressureSizeCurve[1] = 0.0f;
    preset.pressureSizeCurve[2] = 0.0f;
    preset.pressureSizeCurve[3] = 1.0f;
    preset.pressureAlphaCurve[0] = 0.0f;
    preset.pressureAlphaCurve[1] = 0.0f;
    preset.pressureAlphaCurve[2] = 1.0f;
    preset.pressureAlphaCurve[3] = 1.0f;
    return preset;
}

std::vector<RawStylusPoint> linePoints(float x0, float x1, float step, float pressure) {
    std::vector<RawStylusPoint> pts;
    for (float x = x0; x <= x1 + 1e-3f; x += step) {
        RawStylusPoint p;
        p.x = x;
        p.y = 40.0f;
        p.pressure = pressure;
        p.tilt = 0.2f;
        p.orientation = 0.4f;
        pts.push_back(p);
    }
    return pts;
}

void testRemainderMatchesAcrossBatches() {
    BrushPreset preset = testPreset();
    auto pts = linePoints(0.0f, 180.0f, 6.0f, 1.0f);

    StrokeInterpolator whole;
    std::vector<BrushStampInstance> wholeStamps;
    whole.appendPoints(pts.data(), pts.size(), preset, wholeStamps);

    StrokeInterpolator split;
    std::vector<BrushStampInstance> splitStamps;
    size_t mid = pts.size() / 2;
    split.appendPoints(pts.data(), mid, preset, splitStamps);
    float remainderAfterFirst = split.distanceRemainder();
    split.appendPoints(pts.data() + mid, pts.size() - mid, preset, splitStamps);

    expect(wholeStamps.size() == splitStamps.size(), "batch split keeps stamp count");
    size_t n = std::min(wholeStamps.size(), splitStamps.size());
    bool positionsMatch = true;
    for (size_t i = 0; i < n; ++i) {
        if (std::fabs(wholeStamps[i].posX - splitStamps[i].posX) > 1e-3f ||
            std::fabs(wholeStamps[i].posY - splitStamps[i].posY) > 1e-3f) {
            positionsMatch = false;
            break;
        }
    }
    expect(positionsMatch, "distanceRemainder carries across ACTION_MOVE batches");
    expect(remainderAfterFirst >= 0.0f, "remainder stays non-negative");
    expect(!wholeStamps.empty(), "line produces stamps");
    for (const auto& stamp : wholeStamps) {
        expect(std::fabs(stamp.posY - 40.0f) < 0.05f, "collinear centripetal stamps stay on the line");
        expect(stamp.isPredicted == 0.0f, "real stamps are not predicted");
    }
}

void testPressureCurvesAndGrainMode() {
    BrushPreset preset = testPreset();
    RawStylusPoint light;
    light.x = 10.f;
    light.y = 10.f;
    light.pressure = 0.0f;
    RawStylusPoint heavy = light;
    heavy.x = 80.f;
    heavy.pressure = 1.0f;

    StrokeInterpolator spline;
    std::vector<BrushStampInstance> stamps;
    RawStylusPoint pair[2] = {light, heavy};
    spline.appendPoints(pair, 1, preset, stamps);
    expect(!stamps.empty(), "down sample emits an anchor stamp");
    float lightRadius = stamps.front().radius;
    expectNear(lightRadius, std::max(0.75f, preset.baseRadius * 0.05f), 0.02f, "zero pressure uses the curve floor");

    preset.grainTexturizedMode = false;
    StrokeInterpolator moving;
    std::vector<BrushStampInstance> moved;
    moving.appendPoints(&heavy, 1, preset, moved);
    expect(!moved.empty(), "moving-grain anchor exists");
    expect(std::fabs(moved.front().grainOffsetX - heavy.x * 0.002f) < 1e-5f, "moving grain offsets with the stamp");
    expect(std::fabs(moved.front().grainOffsetY - heavy.y * 0.002f) < 1e-5f, "moving grain Y offset");

    preset.grainTexturizedMode = true;
    StrokeInterpolator locked;
    std::vector<BrushStampInstance> lockedStamps;
    locked.appendPoints(&heavy, 1, preset, lockedStamps);
    expectNear(lockedStamps.front().grainOffsetX, 0.0f, 1e-6f, "canvas-locked grain offset X is zero");
    expectNear(lockedStamps.front().grainOffsetY, 0.0f, 1e-6f, "canvas-locked grain offset Y is zero");
    expect(lockedStamps.front().radius > lightRadius, "full pressure is larger than zero pressure");
}

void testPredictedDoesNotAdvanceRemainder() {
    BrushPreset preset = testPreset();
    auto pts = linePoints(0.0f, 90.0f, 8.0f, 0.8f);
    StrokeInterpolator real;
    std::vector<BrushStampInstance> realStamps;
    real.appendPoints(pts.data(), pts.size(), preset, realStamps);
    float before = real.distanceRemainder();
    StrokeInterpolator untouched = real;

    RawStylusPoint predicted = pts.back();
    predicted.x += 18.0f;
    predicted.isPredicted = 1.0f;
    std::vector<BrushStampInstance> nibs;
    real.previewPredictedPoints(&predicted, 1, preset, nibs);

    expectNear(real.distanceRemainder(), before, 1e-6f, "predicted preview does not consume distanceRemainder");
    expect(!nibs.empty(), "predicted preview emits a nib");
    for (const auto& nib : nibs) {
        expect(nib.isPredicted == 1.0f, "preview stamps are marked isPredicted");
    }

    RawStylusPoint more = predicted;
    more.isPredicted = 0.0f;
    more.x += 24.0f;
    std::vector<BrushStampInstance> afterPreview;
    std::vector<BrushStampInstance> afterClean;
    real.appendPoints(&more, 1, preset, afterPreview);
    untouched.appendPoints(&more, 1, preset, afterClean);
    expect(afterPreview.size() == afterClean.size(), "preview does not change the next real batch count");
    if (afterPreview.size() == afterClean.size()) {
        for (size_t i = 0; i < afterPreview.size(); ++i) {
            expectNear(afterPreview[i].posX, afterClean[i].posX, 1e-3f, "preview does not move the next real stamp");
        }
    }
}

void testCornerStaysBounded() {
    BrushPreset preset = testPreset();
    preset.spacingRatio = 0.15f;
    RawStylusPoint pts[8];
    float coords[8][2] = {
        {0, 0}, {40, 0}, {80, 0}, {80, 40}, {80, 80}, {40, 80}, {0, 80}, {0, 40}
    };
    for (int i = 0; i < 8; ++i) {
        pts[i].x = coords[i][0];
        pts[i].y = coords[i][1];
        pts[i].pressure = 0.7f;
    }
    StrokeInterpolator spline;
    std::vector<BrushStampInstance> stamps;
    spline.appendPoints(pts, 8, preset, stamps);
    spline.finishStroke(preset, stamps);
    expect(stamps.size() > 4, "corner path emits a run of stamps");
    for (const auto& stamp : stamps) {
        expect(std::isfinite(stamp.posX) && std::isfinite(stamp.posY), "stamps are finite");
        expect(stamp.posX > -20.0f && stamp.posX < 100.0f, "centripetal corner does not explode in X");
        expect(stamp.posY > -20.0f && stamp.posY < 100.0f, "centripetal corner does not explode in Y");
    }
}

void testViewProjAndTiles() {
    ViewportCamera camera;
    float c2s[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    float s2c[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    camera.setViewport(c2s, s2c, 1024.f, 1024.f, 1024.f, 1024.f);

    auto gles = camera.buildViewProjMatrix(200.f, 100.f, false);
    expectNear(gles[12], -1.f, 1e-4f, "GLES origin maps to NDC x=-1");
    expectNear(gles[13], 1.f, 1e-4f, "GLES origin maps to NDC y=+1");

    float x = 200.f;
    float y = 100.f;
    float ndcX = gles[0] * x + gles[4] * y + gles[12];
    float ndcY = gles[1] * x + gles[5] * y + gles[13];
    expectNear(ndcX, 1.f, 1e-4f, "GLES bottom-right x is +1");
    expectNear(ndcY, -1.f, 1e-4f, "GLES bottom-right y is -1");

    auto vk = camera.buildViewProjMatrix(200.f, 100.f, true);
    expectNear(vk[12], -1.f, 1e-4f, "Vulkan origin x is -1");
    expectNear(vk[13], -1.f, 1e-4f, "Vulkan origin y is -1");
    float vkX = vk[0] * x + vk[4] * y + vk[12];
    float vkY = vk[1] * x + vk[5] * y + vk[13];
    expectNear(vkX, 1.f, 1e-4f, "Vulkan far corner x is +1");
    expectNear(vkY, 1.f, 1e-4f, "Vulkan far corner y is +1");

    TileBounds full = camera.visibleTiles;
    expect(full.minTx == 0 && full.minTy == 0, "identity view starts at tile 0");
    expect(full.maxTx == 3 && full.maxTy == 3, "1024px canvas covers tiles 0..3");

    float zoomScreenToCanvas[9] = {0.25f, 0, 0, 0, 0.25f, 0, 0, 0, 1};
    float zoomCanvasToScreen[9] = {4.f, 0, 0, 0, 4.f, 0, 0, 0, 1};
    camera.setViewport(zoomCanvasToScreen, zoomScreenToCanvas, 1024.f, 1024.f, 1024.f, 1024.f);
    expect(camera.visibleTiles.minTx == 0 && camera.visibleTiles.minTy == 0, "zoomed origin tile is 0");
    expect(camera.visibleTiles.maxTx <= 1 && camera.visibleTiles.maxTy <= 1, "4x zoom culls to the first tiles");
    expectNear(camera.currentScale(), 4.f, 1e-4f, "currentScale reads the canvas-to-screen column");

    float offscreen[9] = {1, 0, -4000, 0, 1, -4000, 0, 0, 1};
    camera.setViewport(c2s, offscreen, 512.f, 512.f, 2048.f, 2048.f);
    expect(camera.visibleTiles.minTx == 0 && camera.visibleTiles.minTy == 0, "negative canvas coords clamp to tile 0");
}

void testScissorAndPresentation() {
    float identity3[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    float identity4[16] = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1
    };
    GlScissor scissor = canvasAabbToGlScissor(
        90.f, 90.f, 110.f, 110.f,
        identity3, identity4, 800.f, 1000, 800
    );
    expect(scissor.valid, "identity scissor is valid");
    expect(scissor.x == 88 && scissor.width == 24, "identity scissor x span");
    expect(scissor.y == 688 && scissor.height == 24, "identity scissor flips Y into GL window space");

    float flip[16] = {
        1, 0, 0, 0,
        0, -1, 0, 0,
        0, 0, 1, 0,
        0, 800, 0, 1
    };
    GlScissor flipped = canvasAabbToGlScissor(
        90.f, 90.f, 110.f, 110.f,
        identity3, flip, 800.f, 1000, 800
    );
    expect(flipped.valid, "Y-flipped buffer scissor is valid");
    expect(flipped.x == scissor.x && flipped.y == scissor.y, "Y-flipped transform lands on the same GL scissor");
    expect(flipped.width == scissor.width && flipped.height == scissor.height, "Y-flipped scissor size matches");

    ViewportCamera camera;
    float c2s[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    float s2c[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    camera.setViewport(c2s, s2c, 1000.f, 800.f, 1000.f, 800.f);
    float mvp[16];
    camera.buildPresentationMvp(mvp, 1000.f, 800.f, identity4);
    float ortho[16];
    buildOrthoMatrix(ortho, 0.f, 1000.f, 0.f, 800.f);
    bool same = true;
    for (int i = 0; i < 16; ++i) {
        if (std::fabs(mvp[i] - ortho[i]) > 1e-4f) same = false;
    }
    expect(same, "identity camera presentation matches the Phase 1 ortho");
}

} // namespace

int main() {
    testRemainderMatchesAcrossBatches();
    testPressureCurvesAndGrainMode();
    testPredictedDoesNotAdvanceRemainder();
    testCornerStaysBounded();
    testViewProjAndTiles();
    testScissorAndPresentation();
    if (gFailures != 0) {
        std::cerr << gFailures << " failure(s)\n";
        return 1;
    }
    std::cout << "phase2 host tests passed\n";
    return 0;
}
