#include "diag/diag_android.h"

#include <jni.h>
#include <android/asset_manager_jni.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "brush/brush_spline.h"
#include "camera/viewport_camera.h"
#include "core/vulkan_context.h"
#include "core/vulkan_stroke_compositor.h"
#include "gles/gles_stroke_renderer.h"
#include "interop/ahb_interop.h"
#include "layers/layer_document.h"
#include "layers/tile_types.h"
#include "phase5/phase5_session.h"
#include "storage/document_serializer.h"

#include <unistd.h>

#define LOGI(...) KLOG_I("KravationJNI", __VA_ARGS__)
#define LOGE(...) KLOG_E("KravationJNI", __VA_ARGS__)

namespace {

constexpr int kFloatsPerPoint = 6; // [x, y, pressure, tilt, orientation, isPredicted]

struct BrushStyle {
    BrushPreset preset{};
    float color[4] = {0.96f, 0.97f, 0.99f, 1.0f};
    float grainContrast = 0.45f;
    float grainBlend = 0.0f;
    int shapeId = 0;
    int grainId = 0;

    float masterOpacity() const { return color[3]; }
};

struct ArtEngineContext {
    std::mutex mutex;
    jobject assetManagerGlobalRef = nullptr;
    AAssetManager* assetManager = nullptr;

    VulkanContext vulkan;
    VulkanStrokeCompositor vkCompositor;
    bool vulkanReady = false;

    SharedStrokeSurface activeStrokeSurface;
    SharedStrokeSurface committedCanvasSurface;
    GlesStrokeRenderer glesRenderer;
    LayerDocument document;
    ViewportCamera camera;

    StrokeInterpolator spline;
    BrushStyle liveStyle{};
    BrushStyle strokeStyle{};
    bool strokeOpen = false;
    Phase5Session phase5;
    float antPhase = 0.f;
    bool guideAnchorValid = false;
    float guideAnchorX = 0.f;
    float guideAnchorY = 0.f;
    std::vector<float> guideSegments;

    std::vector<RawStylusPoint> realPointScratch;
    std::vector<RawStylusPoint> predictedPointScratch;
    std::vector<BrushStampInstance> stampScratch;
    std::vector<BrushStampInstance> predictedStampScratch;
    std::vector<BrushStampInstance> currentStrokeStamps;

    bool ensureGpuSurfacesOnGlThread(uint32_t logicalW, uint32_t logicalH) {
        if (!vulkanReady || !assetManager || logicalW == 0 || logicalH == 0) {
            return false;
        }

        bool hadCurrentContext = glesRenderer.isContextCurrent();
        if (!glesRenderer.ensureInitialized(assetManager)) {
            return false;
        }
        if (!vkCompositor.initialize(vulkan, assetManager)) {
            return false;
        }
        if (!document.initialize(vulkan, assetManager)) {
            LOGE("Sparse layer document failed to initialize; strokes fall back to the full-canvas composite");
        }

        const uint32_t canvasW = document.boundCanvasWidth() != 0 ? document.boundCanvasWidth() : logicalW;
        const uint32_t canvasH = document.boundCanvasHeight() != 0 ? document.boundCanvasHeight() : logicalH;
        const bool resized = activeStrokeSurface.width != 0 &&
            (activeStrokeSurface.width != canvasW || activeStrokeSurface.height != canvasH);
        const bool needsCreate = !hadCurrentContext || resized ||
            activeStrokeSurface.glFbo == 0 ||
            committedCanvasSurface.glTexture == 0 ||
            activeStrokeSurface.width != canvasW ||
            activeStrokeSurface.height != canvasH;

        if (resized) {
            currentStrokeStamps.clear();
            spline.reset();
        }

        if (needsCreate) {
            vkCompositor.invalidateCachedFramebuffers(vulkan.device);
            if (!activeStrokeSurface.create(canvasW, canvasH, vulkan)) {
                return false;
            }
            if (!committedCanvasSurface.create(canvasW, canvasH, vulkan)) {
                return false;
            }
            int clearFd = vkCompositor.clearCanvas(vulkan, committedCanvasSurface, -1);
            glesRenderer.waitOnVulkanFenceFd(clearFd);
            document.onCanvasResized(canvasW, canvasH);
            document.invalidateFlattened();
        }
        if (document.needsRestore()) {
            document.restorePending(vulkan);
            document.invalidateFlattened();
        }

        if (camera.canvasWidth != static_cast<float>(canvasW) ||
            camera.canvasHeight != static_cast<float>(canvasH)) {
            float viewW = camera.viewWidth;
            float viewH = camera.viewHeight;
            if (viewW <= 1.5f || viewH <= 1.5f) {
                viewW = static_cast<float>(logicalW);
                viewH = static_cast<float>(logicalH);
            }
            camera.setViewport(
                camera.canvasToScreen.data(),
                camera.screenToCanvas.data(),
                viewW,
                viewH,
                static_cast<float>(canvasW),
                static_cast<float>(canvasH)
            );
        }
        if (phase5.guideMode != GuideMode::Off) {
            guideSegments = phase5.guideLines(static_cast<float>(canvasW), static_cast<float>(canvasH));
        }
        return true;
    }

    uint32_t canvasWidthPx() const {
        if (document.boundCanvasWidth() != 0) return document.boundCanvasWidth();
        if (activeStrokeSurface.width != 0) return activeStrokeSurface.width;
        return 1;
    }

    uint32_t canvasHeightPx() const {
        if (document.boundCanvasHeight() != 0) return document.boundCanvasHeight();
        if (activeStrokeSurface.height != 0) return activeStrokeSurface.height;
        return 1;
    }

    void rememberRealStamps(const std::vector<BrushStampInstance>& batch) {
        currentStrokeStamps.reserve(currentStrokeStamps.size() + batch.size());
        for (BrushStampInstance stamp : batch) {
            stamp.isPredicted = 0.0f;
            currentStrokeStamps.push_back(stamp);
        }
    }

    bool undoUnlocked() {
        if (strokeOpen || !document.gpuReady()) {
            return false;
        }
        const bool ok = document.undo(vulkan);
        LOGI("Undo %s", ok ? "ok" : "empty");
        return ok;
    }

    bool redoUnlocked() {
        if (strokeOpen || !document.gpuReady()) {
            return false;
        }
        const bool ok = document.redo(vulkan);
        LOGI("Redo %s", ok ? "ok" : "empty");
        return ok;
    }

    int packHistory() const {
        return document.packHistory();
    }
};

void readViewToBuffer(JNIEnv* env, jfloatArray transformArr, float out[16]) {
    const float identity[16] = {
        1.f, 0.f, 0.f, 0.f,
        0.f, 1.f, 0.f, 0.f,
        0.f, 0.f, 1.f, 0.f,
        0.f, 0.f, 0.f, 1.f
    };
    std::memcpy(out, identity, sizeof(identity));
    if (transformArr == nullptr || env->GetArrayLength(transformArr) < 16) {
        return;
    }
    env->GetFloatArrayRegion(transformArr, 0, 16, out);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        std::memcpy(out, identity, sizeof(identity));
    }
}

GlScissor scissorForPredicted(
    const ArtEngineContext& ctx,
    const std::vector<BrushStampInstance>& predicted,
    const float viewToBuffer[16],
    float viewHeight,
    int bufferWidth,
    int bufferHeight
) {
    if (predicted.empty()) {
        return {};
    }
    float minX = 1e9f;
    float minY = 1e9f;
    float maxX = -1e9f;
    float maxY = -1e9f;
    for (const BrushStampInstance& stamp : predicted) {
        minX = std::min(minX, stamp.posX - stamp.radius);
        minY = std::min(minY, stamp.posY - stamp.radius);
        maxX = std::max(maxX, stamp.posX + stamp.radius);
        maxY = std::max(maxY, stamp.posY + stamp.radius);
    }
    return canvasAabbToGlScissor(
        minX,
        minY,
        maxX,
        maxY,
        ctx.camera.canvasToScreen.data(),
        viewToBuffer,
        viewHeight,
        bufferWidth,
        bufferHeight
    );
}

const char* rendererStatus(const ArtEngineContext& ctx) {
    const bool glesReady = ctx.glesRenderer.isReady();
    const bool compositorReady = ctx.vkCompositor.isReady();
    if (ctx.vulkanReady && compositorReady && glesReady) {
        return "Vulkan+GLES";
    }
    if (ctx.vulkanReady && compositorReady) {
        return "Vulkan";
    }
    if (glesReady) {
        return "GLES";
    }
    return "idle";
}

std::string formatEngineSnapshot(ArtEngineContext* ctx) {
    char buf[1536];
    if (ctx == nullptr) {
        std::snprintf(buf, sizeof(buf), "renderer=destroyed\nvulkan=destroyed\n");
        return std::string(buf);
    }
    std::lock_guard<std::mutex> lock(ctx->mutex);
    const int history = ctx->document.packHistory();
    const unsigned undoCount = static_cast<unsigned>(history & 0xFFFF);
    const unsigned redoCount = static_cast<unsigned>((history >> 16) & 0xFFFF);
    std::snprintf(
        buf,
        sizeof(buf),
        "renderer=%s\n"
        "vulkan=%s\n"
        "gpu=%s\n"
        "descriptorIndexing=%d\n"
        "bindlessComposite=%d\n"
        "foreignQueue=%d\n"
        "gles=%s\n"
        "compositor=%s\n"
        "layers=%s\n"
        "stroke=%s\n"
        "canvas=%ux%u\n"
        "undo=%u\n"
        "redo=%u\n"
        "committed=%u\n",
        rendererStatus(*ctx),
        ctx->vulkanReady ? "ready" : "unavailable",
        ctx->vulkan.gpuName.c_str(),
        ctx->vulkan.hasDescriptorIndexing ? 1 : 0,
        ctx->vulkan.bindlessCompositeReady ? 1 : 0,
        ctx->vulkan.hasForeignQueueFamily ? 1 : 0,
        ctx->glesRenderer.isReady() ? "ready" : "idle",
        ctx->vkCompositor.isReady() ? "ready" : "idle",
        ctx->document.gpuReady() ? "ready" : "idle",
        ctx->strokeOpen ? "open" : "idle",
        ctx->committedCanvasSurface.width,
        ctx->committedCanvasSurface.height,
        undoCount,
        redoCount,
        undoCount
    );
    return std::string(buf);
}

std::string jstringToUtf(JNIEnv* env, jstring value) {
    if (value == nullptr) return {};
    const char* chars = env->GetStringUTFChars(value, nullptr);
    if (chars == nullptr) return {};
    std::string out(chars);
    env->ReleaseStringUTFChars(value, chars);
    return out;
}

float linearToSrgbChannel(float c) {
    c = std::max(c, 0.f);
    if (c <= 0.0031308f) return 12.92f * c;
    return 1.055f * std::pow(c, 1.f / 2.4f) - 0.055f;
}

void strokePreviewColor(const ArtEngineContext& ctx, const BrushStyle& style, float out[4]) {
    if (ctx.document.erasing()) {
        ctx.document.backgroundLinear(out);
        out[3] = style.color[3];
    } else {
        std::memcpy(out, style.color, sizeof(float) * 4);
    }
}

int linearPremulToArgb(float r, float g, float b, float a) {
    a = std::clamp(a, 0.f, 1.f);
    if (a > 1e-5f) {
        r /= a;
        g /= a;
        b /= a;
    } else {
        r = g = b = 0.f;
    }
    auto channel = [](float v) {
        return static_cast<int>(std::lround(std::clamp(linearToSrgbChannel(v), 0.f, 1.f) * 255.f));
    };
    const int ai = static_cast<int>(std::lround(a * 255.f));
    return (ai << 24) | (channel(r) << 16) | (channel(g) << 8) | channel(b);
}

void paintLockedShape(ArtEngineContext& ctx, const std::vector<ShapePoint>& points) {
    if (ctx.activeStrokeSurface.glFbo == 0 || points.empty()) return;
    const BrushStyle& style = ctx.strokeOpen ? ctx.strokeStyle : ctx.liveStyle;
    ctx.spline.reset();
    ctx.currentStrokeStamps.clear();
    ctx.glesRenderer.clearFboTransparent(
        ctx.activeStrokeSurface.glFbo,
        ctx.activeStrokeSurface.width,
        ctx.activeStrokeSurface.height
    );
    std::vector<BrushStampInstance> stamps;
    stamps.reserve(points.size());
    float rotation = 0.f;
    for (size_t i = 0; i < points.size(); ++i) {
        if (i + 1 < points.size()) {
            rotation = std::atan2(points[i + 1].y - points[i].y, points[i + 1].x - points[i].x);
        }
        BrushStampInstance stamp;
        stamp.posX = points[i].x;
        stamp.posY = points[i].y;
        stamp.radius = std::max(style.preset.baseRadius, 0.5f);
        stamp.rotation = rotation;
        stamp.alpha = 1.f;
        stamp.grainScale = style.preset.grainScale;
        stamps.push_back(stamp);
    }
    const uint32_t canvasW = ctx.canvasWidthPx();
    const uint32_t canvasH = ctx.canvasHeightPx();
    float drawColor[4];
    strokePreviewColor(ctx, style, drawColor);
    float canvasOrtho[16];
    buildOrthoMatrix(canvasOrtho, 0.f, static_cast<float>(canvasW), 0.f, static_cast<float>(canvasH));
    ctx.glesRenderer.renderRealStampsToStrokeSurface(
        ctx.activeStrokeSurface.glFbo,
        canvasW,
        canvasH,
        canvasOrtho,
        drawColor,
        style.grainContrast,
        style.grainBlend,
        style.shapeId,
        style.grainId,
        stamps
    );
    ctx.rememberRealStamps(stamps);
}

float shapeSpacing(const ArtEngineContext& ctx) {
    const BrushStyle& style = ctx.strokeOpen ? ctx.strokeStyle : ctx.liveStyle;
    return std::max(1.5f, style.preset.baseRadius * std::max(style.preset.spacingRatio, 0.05f));
}

} // namespace

extern "C" {

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* /*vm*/, void* /*reserved*/) {
    // Construct the diagnostic ring before any stylus batch so push stays allocation-free.
    kravation::diag::sharedDiagRing();
    return JNI_VERSION_1_6;
}

JNIEXPORT jlong JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeCreateEngine(
    JNIEnv* env,
    jobject /*thiz*/,
    jobject jAssetManager
) {
    auto* ctx = new ArtEngineContext();
    ctx->realPointScratch.reserve(256);
    ctx->predictedPointScratch.reserve(32);
    ctx->stampScratch.reserve(1024);
    ctx->predictedStampScratch.reserve(64);
    ctx->currentStrokeStamps.reserve(2048);

    if (jAssetManager != nullptr) {
        ctx->assetManagerGlobalRef = env->NewGlobalRef(jAssetManager);
        ctx->assetManager = AAssetManager_fromJava(env, ctx->assetManagerGlobalRef);
    }

    ctx->vulkanReady = ctx->vulkan.initialize(false);
    if (!ctx->vulkanReady) {
        LOGE("VulkanContext failed to initialize");
    }
    return reinterpret_cast<jlong>(ctx);
}

JNIEXPORT jstring JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeGetGpuStatus(
    JNIEnv* env,
    jobject /*thiz*/,
    jlong handle
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx || !ctx->vulkanReady) {
        return env->NewStringUTF("Vulkan Unavailable");
    }
    return env->NewStringUTF(ctx->vulkan.gpuName.c_str());
}

JNIEXPORT jstring JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativePullDiagnostics(
    JNIEnv* env,
    jobject /*thiz*/
) {
    const std::string dump = kravation::diag::sharedDiagRing().formatDumpString();
    return env->NewStringUTF(dump.c_str());
}

JNIEXPORT jstring JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativePullEngineSnapshot(
    JNIEnv* env,
    jobject /*thiz*/,
    jlong handle
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    const std::string snapshot = formatEngineSnapshot(ctx);
    return env->NewStringUTF(snapshot.c_str());
}

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeClearDiagnostics(
    JNIEnv* /*env*/,
    jobject /*thiz*/
) {
    kravation::diag::sharedDiagRing().clear();
}

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeApplyBrushPreset(
    JNIEnv* env,
    jobject /*thiz*/,
    jlong handle,
    jfloat baseRadiusPx,
    jfloat spacingRatio,
    jfloat grainScale,
    jboolean grainTexturized,
    jboolean followStrokeAngle,
    jfloatArray curves,
    jfloat grainContrast,
    jfloat grainBlend,
    jint shapeId,
    jint grainId,
    jfloat linearR,
    jfloat linearG,
    jfloat linearB,
    jfloat opacity
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx || curves == nullptr || env->GetArrayLength(curves) < 8) {
        return;
    }
    float curve[8];
    env->GetFloatArrayRegion(curves, 0, 8, curve);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return;
    }

    std::lock_guard<std::mutex> lock(ctx->mutex);
    BrushPreset& preset = ctx->liveStyle.preset;
    preset.baseRadius = std::clamp(baseRadiusPx, 0.75f, 256.0f);
    preset.spacingRatio = std::clamp(spacingRatio, 0.02f, 1.5f);
    preset.grainScale = std::clamp(grainScale, 0.15f, 8.0f);
    preset.grainTexturizedMode = grainTexturized == JNI_TRUE;
    preset.followStrokeAngle = followStrokeAngle == JNI_TRUE;
    for (int i = 0; i < 4; ++i) {
        preset.pressureSizeCurve[i] = std::clamp(curve[i], 0.0f, 1.0f);
        preset.pressureAlphaCurve[i] = std::clamp(curve[4 + i], 0.0f, 1.0f);
    }
    ctx->liveStyle.grainContrast = std::clamp(grainContrast, 0.0f, 2.0f);
    ctx->liveStyle.grainBlend = std::clamp(grainBlend, 0.0f, 1.0f);
    ctx->liveStyle.shapeId = static_cast<int>(shapeId);
    ctx->liveStyle.grainId = static_cast<int>(grainId);
    ctx->liveStyle.color[0] = std::clamp(linearR, 0.0f, 1.0f);
    ctx->liveStyle.color[1] = std::clamp(linearG, 0.0f, 1.0f);
    ctx->liveStyle.color[2] = std::clamp(linearB, 0.0f, 1.0f);
    ctx->liveStyle.color[3] = std::clamp(opacity, 0.02f, 1.0f);
}

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeSetViewport(
    JNIEnv* env,
    jobject /*thiz*/,
    jlong handle,
    jfloatArray canvasToScreen,
    jfloatArray screenToCanvas,
    jfloat viewWidth,
    jfloat viewHeight,
    jfloat canvasWidth,
    jfloat canvasHeight,
    jintArray tileOut
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx || canvasToScreen == nullptr || screenToCanvas == nullptr) {
        return;
    }
    if (env->GetArrayLength(canvasToScreen) < 9 || env->GetArrayLength(screenToCanvas) < 9) {
        return;
    }
    float c2s[9];
    float s2c[9];
    env->GetFloatArrayRegion(canvasToScreen, 0, 9, c2s);
    env->GetFloatArrayRegion(screenToCanvas, 0, 9, s2c);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return;
    }

    std::lock_guard<std::mutex> lock(ctx->mutex);
    ctx->camera.setViewport(c2s, s2c, viewWidth, viewHeight, canvasWidth, canvasHeight);
    if (tileOut != nullptr && env->GetArrayLength(tileOut) >= 4) {
        jint tiles[4] = {
            ctx->camera.visibleTiles.minTx,
            ctx->camera.visibleTiles.minTy,
            ctx->camera.visibleTiles.maxTx,
            ctx->camera.visibleTiles.maxTy
        };
        env->SetIntArrayRegion(tileOut, 0, 4, tiles);
    }
}

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeBeginStroke(
    JNIEnv* /*env*/,
    jobject /*thiz*/,
    jlong handle
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    ctx->spline.reset();
    ctx->currentStrokeStamps.clear();
    ctx->strokeStyle = ctx->liveStyle;
    ctx->strokeOpen = true;
    ctx->phase5.shapeLocked = false;
    ctx->guideAnchorValid = false;
    if (ctx->activeStrokeSurface.glFbo != 0) {
        ctx->glesRenderer.clearFboTransparent(
            ctx->activeStrokeSurface.glFbo,
            ctx->activeStrokeSurface.width,
            ctx->activeStrokeSurface.height
        );
    }
}

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeDrawFrontBuffer(
    JNIEnv* env,
    jobject /*thiz*/,
    jlong handle,
    jint logicalWidth,
    jint logicalHeight,
    jint targetFboId,
    jint bufferWidth,
    jint bufferHeight,
    jfloatArray transformArr,
    jobject pointBuffer,
    jint pointCount
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx || pointCount <= 0 || logicalWidth <= 0 || logicalHeight <= 0) {
        return;
    }

    std::lock_guard<std::mutex> lock(ctx->mutex);
    if (!ctx->ensureGpuSurfacesOnGlThread(
            static_cast<uint32_t>(logicalWidth),
            static_cast<uint32_t>(logicalHeight))) {
        return;
    }

    const auto* rawFloats = static_cast<const float*>(env->GetDirectBufferAddress(pointBuffer));
    if (!rawFloats) {
        return;
    }
    const jlong capBytes = env->GetDirectBufferCapacity(pointBuffer);
    const int maxPoints = static_cast<int>(capBytes / (kFloatsPerPoint * static_cast<jlong>(sizeof(float))));
    if (maxPoints <= 0) {
        return;
    }
    if (pointCount > maxPoints) {
        pointCount = maxPoints;
    }

    float viewToBuffer[16];
    readViewToBuffer(env, transformArr, viewToBuffer);

    ctx->realPointScratch.clear();
    ctx->predictedPointScratch.clear();
    for (int i = 0; i < pointCount; ++i) {
        const float* p = rawFloats + (i * kFloatsPerPoint);
        RawStylusPoint pt{
            .x = p[0],
            .y = p[1],
            .pressure = p[2],
            .tilt = p[3],
            .orientation = p[4],
            .isPredicted = p[5] > 0.5f ? 1.0f : 0.0f,
        };
        if (ctx->phase5.assisted && ctx->phase5.guideMode != GuideMode::Off && pt.isPredicted < 0.5f) {
            if (!ctx->guideAnchorValid) {
                ctx->guideAnchorValid = true;
                ctx->guideAnchorX = pt.x;
                ctx->guideAnchorY = pt.y;
            }
            const float zoom = std::max(ctx->camera.currentScale(), 0.05f);
            float ox = pt.x;
            float oy = pt.y;
            if (ctx->phase5.constrain(
                    ctx->guideAnchorX,
                    ctx->guideAnchorY,
                    pt.x,
                    pt.y,
                    18.f / zoom,
                    static_cast<float>(ctx->canvasWidthPx()),
                    static_cast<float>(ctx->canvasHeightPx()),
                    ox,
                    oy)) {
                pt.x = ox;
                pt.y = oy;
            }
        }
        if (pt.isPredicted > 0.5f) {
            ctx->predictedPointScratch.push_back(pt);
        } else {
            ctx->realPointScratch.push_back(pt);
        }
    }

    const BrushStyle& style = ctx->strokeOpen ? ctx->strokeStyle : ctx->liveStyle;

    if (ctx->phase5.shapeLocked) {
        const uint32_t canvasW = ctx->canvasWidthPx();
        const uint32_t canvasH = ctx->canvasHeightPx();
        float drawColor[4];
        strokePreviewColor(*ctx, style, drawColor);
        float frontMvp[16];
        ctx->camera.buildPresentationMvp(
            frontMvp,
            static_cast<float>(bufferWidth),
            static_cast<float>(bufferHeight),
            viewToBuffer
        );
        ctx->predictedStampScratch.clear();
        ctx->glesRenderer.presentActiveStrokeToFrontBuffer(
            ctx->activeStrokeSurface.glTexture,
            canvasW,
            canvasH,
            static_cast<GLuint>(targetFboId),
            static_cast<uint32_t>(bufferWidth),
            static_cast<uint32_t>(bufferHeight),
            frontMvp,
            style.masterOpacity(),
            drawColor,
            style.grainContrast,
            style.grainBlend,
            style.shapeId,
            style.grainId,
            ctx->predictedStampScratch,
            false,
            0,
            0,
            0,
            0,
            ctx->document.erasing(),
            ctx->committedCanvasSurface.glTexture
        );
        return;
    }

    ctx->stampScratch.clear();
    if (!ctx->realPointScratch.empty()) {
        ctx->spline.appendPoints(
            ctx->realPointScratch.data(),
            ctx->realPointScratch.size(),
            style.preset,
            ctx->stampScratch
        );
    }

    ctx->predictedStampScratch.clear();
    if (!ctx->predictedPointScratch.empty()) {
        ctx->spline.previewPredictedPoints(
            ctx->predictedPointScratch.data(),
            ctx->predictedPointScratch.size(),
            style.preset,
            ctx->predictedStampScratch
        );
    }

    const uint32_t canvasW = ctx->canvasWidthPx();
    const uint32_t canvasH = ctx->canvasHeightPx();
    float drawColor[4];
    strokePreviewColor(*ctx, style, drawColor);
    float canvasOrtho[16];
    buildOrthoMatrix(
        canvasOrtho,
        0.0f,
        static_cast<float>(canvasW),
        0.0f,
        static_cast<float>(canvasH)
    );
    if (!ctx->stampScratch.empty()) {
        ctx->glesRenderer.renderRealStampsToStrokeSurface(
            ctx->activeStrokeSurface.glFbo,
            canvasW,
            canvasH,
            canvasOrtho,
            drawColor,
            style.grainContrast,
            style.grainBlend,
            style.shapeId,
            style.grainId,
            ctx->stampScratch
        );
        ctx->rememberRealStamps(ctx->stampScratch);
    }

    float frontMvp[16];
    ctx->camera.buildPresentationMvp(
        frontMvp,
        static_cast<float>(bufferWidth),
        static_cast<float>(bufferHeight),
        viewToBuffer
    );
    GlScissor nib = scissorForPredicted(
        *ctx,
        ctx->predictedStampScratch,
        viewToBuffer,
        static_cast<float>(logicalHeight),
        bufferWidth,
        bufferHeight
    );
    ctx->glesRenderer.presentActiveStrokeToFrontBuffer(
        ctx->activeStrokeSurface.glTexture,
        canvasW,
        canvasH,
        static_cast<GLuint>(targetFboId),
        static_cast<uint32_t>(bufferWidth),
        static_cast<uint32_t>(bufferHeight),
        frontMvp,
        style.masterOpacity(),
        drawColor,
        style.grainContrast,
        style.grainBlend,
        style.shapeId,
        style.grainId,
        ctx->predictedStampScratch,
        nib.valid,
        nib.x,
        nib.y,
        nib.width,
        nib.height,
        ctx->document.erasing(),
        ctx->committedCanvasSurface.glTexture
    );
}

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeCommitStrokeAndDrawMultiBuffer(
    JNIEnv* env,
    jobject /*thiz*/,
    jlong handle,
    jint logicalWidth,
    jint logicalHeight,
    jint targetFboId,
    jint bufferWidth,
    jint bufferHeight,
    jfloatArray transformArr,
    jboolean hasActiveStrokeToCommit
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx || logicalWidth <= 0 || logicalHeight <= 0) {
        return;
    }

    std::lock_guard<std::mutex> lock(ctx->mutex);
    if (!ctx->ensureGpuSurfacesOnGlThread(
            static_cast<uint32_t>(logicalWidth),
            static_cast<uint32_t>(logicalHeight))) {
        return;
    }

    float viewToBuffer[16];
    readViewToBuffer(env, transformArr, viewToBuffer);
    float multiMvp[16];
    ctx->camera.buildPresentationMvp(
        multiMvp,
        static_cast<float>(bufferWidth),
        static_cast<float>(bufferHeight),
        viewToBuffer
    );

    if (hasActiveStrokeToCommit) {
        const BrushStyle& style = ctx->strokeOpen ? ctx->strokeStyle : ctx->liveStyle;
        if (!ctx->phase5.shapeLocked) {
            ctx->stampScratch.clear();
            ctx->spline.finishStroke(style.preset, ctx->stampScratch);
            if (!ctx->stampScratch.empty()) {
                const uint32_t canvasW = ctx->canvasWidthPx();
                const uint32_t canvasH = ctx->canvasHeightPx();
                float drawColor[4];
                strokePreviewColor(*ctx, style, drawColor);
                float canvasOrtho[16];
                buildOrthoMatrix(
                    canvasOrtho,
                    0.0f,
                    static_cast<float>(canvasW),
                    0.0f,
                    static_cast<float>(canvasH)
                );
                ctx->glesRenderer.renderRealStampsToStrokeSurface(
                    ctx->activeStrokeSurface.glFbo,
                    canvasW,
                    canvasH,
                    canvasOrtho,
                    drawColor,
                    style.grainContrast,
                    style.grainBlend,
                    style.shapeId,
                    style.grainId,
                    ctx->stampScratch
                );
                ctx->rememberRealStamps(ctx->stampScratch);
            }
        }

        if (!ctx->currentStrokeStamps.empty()) {
            float minX = 1e9f;
            float minY = 1e9f;
            float maxX = -1e9f;
            float maxY = -1e9f;
            float maxRadius = 0.f;
            for (const BrushStampInstance& stamp : ctx->currentStrokeStamps) {
                minX = std::min(minX, stamp.posX);
                minY = std::min(minY, stamp.posY);
                maxX = std::max(maxX, stamp.posX);
                maxY = std::max(maxY, stamp.posY);
                maxRadius = std::max(maxRadius, stamp.radius);
            }
            minX -= maxRadius;
            minY -= maxRadius;
            maxX += maxRadius;
            maxY += maxRadius;

            int eglFenceFd = ctx->glesRenderer.exportCommitFenceFd();
            int vkDoneFd = -1;
            if (ctx->document.gpuReady()) {
                ctx->phase5.bindSelection(ctx->document);
                vkDoneFd = ctx->document.commitStroke(
                    ctx->vulkan,
                    ctx->activeStrokeSurface,
                    ctx->committedCanvasSurface,
                    minX,
                    minY,
                    maxX,
                    maxY,
                    style.masterOpacity(),
                    eglFenceFd,
                    ctx->camera.visibleTiles.minTx,
                    ctx->camera.visibleTiles.minTy,
                    ctx->camera.visibleTiles.maxTx,
                    ctx->camera.visibleTiles.maxTy
                );
            } else {
                vkDoneFd = ctx->vkCompositor.commitStroke(
                    ctx->vulkan,
                    ctx->activeStrokeSurface,
                    ctx->committedCanvasSurface,
                    style.masterOpacity(),
                    eglFenceFd
                );
            }
            ctx->glesRenderer.waitOnVulkanFenceFd(vkDoneFd);
            ctx->glesRenderer.clearFboTransparent(
                ctx->activeStrokeSurface.glFbo,
                ctx->activeStrokeSurface.width,
                ctx->activeStrokeSurface.height
            );
        }

        ctx->glesRenderer.clearFboTransparent(
            ctx->activeStrokeSurface.glFbo,
            ctx->activeStrokeSurface.width,
            ctx->activeStrokeSurface.height
        );
        ctx->strokeOpen = false;
        ctx->phase5.shapeLocked = false;
        ctx->currentStrokeStamps.clear();
    } else if (ctx->document.gpuReady()) {
        int eglFenceFd = ctx->glesRenderer.exportCommitFenceFd();
        int compositeFd = ctx->document.compositeVisible(
            ctx->vulkan,
            ctx->committedCanvasSurface,
            eglFenceFd,
            ctx->camera.visibleTiles.minTx,
            ctx->camera.visibleTiles.minTy,
            ctx->camera.visibleTiles.maxTx,
            ctx->camera.visibleTiles.maxTy
        );
        ctx->glesRenderer.waitOnVulkanFenceFd(compositeFd);
    }

    const std::vector<float>& ants = ctx->phase5.mask.segments();
    ctx->glesRenderer.renderCommittedCanvasToTarget(
        ctx->committedCanvasSurface.glTexture,
        ctx->canvasWidthPx(),
        ctx->canvasHeightPx(),
        static_cast<GLuint>(targetFboId),
        static_cast<uint32_t>(bufferWidth),
        static_cast<uint32_t>(bufferHeight),
        multiMvp,
        ctx->camera.currentScale(),
        ants.empty() ? nullptr : ants.data(),
        static_cast<int>(ants.size() / 4u),
        ctx->antPhase,
        ctx->guideSegments.empty() ? nullptr : ctx->guideSegments.data(),
        static_cast<int>(ctx->guideSegments.size() / 4u)
    );
}

JNIEXPORT jboolean JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeUndoStroke(
    JNIEnv* /*env*/,
    jobject /*thiz*/,
    jlong handle
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return JNI_FALSE;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    return ctx->undoUnlocked() ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeRedoStroke(
    JNIEnv* /*env*/,
    jobject /*thiz*/,
    jlong handle
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return JNI_FALSE;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    return ctx->redoUnlocked() ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jint JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativePackHistoryCounts(
    JNIEnv* /*env*/,
    jobject /*thiz*/,
    jlong handle
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return 0;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    return ctx->packHistory();
}

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeCancelStrokeOnGlThread(
    JNIEnv* /*env*/,
    jobject /*thiz*/,
    jlong handle
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    ctx->spline.reset();
    ctx->currentStrokeStamps.clear();
    ctx->strokeOpen = false;
    ctx->phase5.shapeLocked = false;
    ctx->guideAnchorValid = false;
    if (ctx->activeStrokeSurface.glFbo != 0) {
        ctx->glesRenderer.clearFboTransparent(
            ctx->activeStrokeSurface.glFbo,
            ctx->activeStrokeSurface.width,
            ctx->activeStrokeSurface.height
        );
    }
}

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeClearCanvasOnGlThread(
    JNIEnv* /*env*/,
    jobject /*thiz*/,
    jlong handle
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    ctx->spline.reset();
    ctx->currentStrokeStamps.clear();
    ctx->strokeOpen = false;
    ctx->document.forgetPixels();
    if (ctx->activeStrokeSurface.glFbo != 0) {
        ctx->glesRenderer.clearFboTransparent(
            ctx->activeStrokeSurface.glFbo,
            ctx->activeStrokeSurface.width,
            ctx->activeStrokeSurface.height
        );
    }
    if (ctx->committedCanvasSurface.vkImage != VK_NULL_HANDLE) {
        int eglFd = ctx->glesRenderer.exportCommitFenceFd();
        int vkDoneFd = ctx->vkCompositor.clearCanvas(
            ctx->vulkan,
            ctx->committedCanvasSurface,
            eglFd
        );
        ctx->glesRenderer.waitOnVulkanFenceFd(vkDoneFd);
    }
}

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeReleaseGlResources(
    JNIEnv* /*env*/,
    jobject /*thiz*/,
    jlong handle
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    ctx->vkCompositor.invalidateCachedFramebuffers(ctx->vulkan.device);
    ctx->activeStrokeSurface.destroy(ctx->vulkan.device);
    ctx->committedCanvasSurface.destroy(ctx->vulkan.device);
    ctx->glesRenderer.destroyGl();
}

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeDestroyEngine(
    JNIEnv* env,
    jobject /*thiz*/,
    jlong handle
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return;
    {
        std::lock_guard<std::mutex> lock(ctx->mutex);
        ctx->document.shutdown();
        ctx->vkCompositor.destroy(ctx->vulkan.device);
        ctx->activeStrokeSurface.destroy(ctx->vulkan.device);
        ctx->committedCanvasSurface.destroy(ctx->vulkan.device);
        ctx->glesRenderer.destroyGl();
        ctx->vulkan.destroy();
        if (ctx->assetManagerGlobalRef != nullptr) {
            env->DeleteGlobalRef(ctx->assetManagerGlobalRef);
            ctx->assetManagerGlobalRef = nullptr;
            ctx->assetManager = nullptr;
        }
    }
    delete ctx;
}

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeSetAvailMem(
    JNIEnv* /*env*/,
    jobject /*thiz*/,
    jlong handle,
    jlong availMem
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx || availMem < 0) return;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    ctx->document.setAvailMem(static_cast<uint64_t>(availMem));
}

JNIEXPORT jint JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeLayerGeneration(
    JNIEnv* /*env*/,
    jobject /*thiz*/,
    jlong handle
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return 0;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    return static_cast<jint>(ctx->document.generation());
}

JNIEXPORT jint JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeCopyLayers(
    JNIEnv* env,
    jobject /*thiz*/,
    jlong handle,
    jintArray out
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx || out == nullptr) return 0;
    const jsize length = env->GetArrayLength(out);
    if (length < 5) return 0;
    std::vector<int> packed(static_cast<size_t>(length));
    int count = 0;
    {
        std::lock_guard<std::mutex> lock(ctx->mutex);
        count = ctx->document.copyLayers(packed.data(), static_cast<int>(length));
    }
    if (count > 0) {
        env->SetIntArrayRegion(out, 0, count * 5, packed.data());
    }
    return count;
}

JNIEXPORT jint JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeAddLayer(
    JNIEnv* /*env*/, jobject /*thiz*/, jlong handle
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return 0;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    return static_cast<jint>(ctx->document.addLayer());
}

JNIEXPORT jboolean JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeDeleteLayer(
    JNIEnv* /*env*/, jobject /*thiz*/, jlong handle, jint layerId
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return JNI_FALSE;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    return ctx->document.deleteLayer(static_cast<uint32_t>(layerId)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeSelectLayer(
    JNIEnv* /*env*/, jobject /*thiz*/, jlong handle, jint layerId
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return JNI_FALSE;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    return ctx->document.selectLayer(static_cast<uint32_t>(layerId)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeMoveLayer(
    JNIEnv* /*env*/, jobject /*thiz*/, jlong handle, jint layerId, jint hudDelta
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return JNI_FALSE;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    return ctx->document.moveLayer(static_cast<uint32_t>(layerId), static_cast<int>(hudDelta)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeSetLayerVisible(
    JNIEnv* /*env*/, jobject /*thiz*/, jlong handle, jint layerId, jboolean visible
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    ctx->document.setVisible(static_cast<uint32_t>(layerId), visible == JNI_TRUE);
}

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeSetLayerAlphaLock(
    JNIEnv* /*env*/, jobject /*thiz*/, jlong handle, jint layerId, jboolean locked
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    ctx->document.setAlphaLock(static_cast<uint32_t>(layerId), locked == JNI_TRUE);
}

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeSetLayerClipping(
    JNIEnv* /*env*/, jobject /*thiz*/, jlong handle, jint layerId, jboolean clipping
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    ctx->document.setClipping(static_cast<uint32_t>(layerId), clipping == JNI_TRUE);
}

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeSetLayerOpacity(
    JNIEnv* /*env*/, jobject /*thiz*/, jlong handle, jint layerId, jfloat opacity
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    ctx->document.setOpacity(static_cast<uint32_t>(layerId), opacity);
}

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeSetLayerBlendMode(
    JNIEnv* /*env*/, jobject /*thiz*/, jlong handle, jint layerId, jint mode
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    ctx->document.setBlendMode(static_cast<uint32_t>(layerId), static_cast<uint32_t>(mode));
}

JNIEXPORT jboolean JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeBindProject(
    JNIEnv* env, jobject /*thiz*/, jlong handle, jstring path
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx || path == nullptr) return JNI_FALSE;
    const std::string directory = jstringToUtf(env, path);
    std::lock_guard<std::mutex> lock(ctx->mutex);
    return ctx->document.bindProject(directory) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeFlushPendingSaves(
    JNIEnv* env, jobject /*thiz*/, jlong handle, jbyteArray thumbnail
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return JNI_FALSE;
    std::vector<uint8_t> webp;
    if (thumbnail != nullptr) {
        const jsize n = env->GetArrayLength(thumbnail);
        if (n > 0) {
            webp.resize(static_cast<size_t>(n));
            env->GetByteArrayRegion(thumbnail, 0, n, reinterpret_cast<jbyte*>(webp.data()));
        }
    }
    std::lock_guard<std::mutex> lock(ctx->mutex);
    ctx->document.flushPendingSaves(webp.empty() ? nullptr : webp.data(), webp.size());
    return JNI_TRUE;
}

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeRetireDocument(
    JNIEnv* env, jobject /*thiz*/, jlong handle, jbyteArray thumbnail
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return;
    std::vector<uint8_t> webp;
    if (thumbnail != nullptr) {
        const jsize n = env->GetArrayLength(thumbnail);
        if (n > 0) {
            webp.resize(static_cast<size_t>(n));
            env->GetByteArrayRegion(thumbnail, 0, n, reinterpret_cast<jbyte*>(webp.data()));
        }
    }
    std::lock_guard<std::mutex> lock(ctx->mutex);
    ctx->document.retireDocument(webp.empty() ? nullptr : webp.data(), webp.size());
}

JNIEXPORT jstring JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeManifestJson(
    JNIEnv* env, jobject /*thiz*/, jlong handle
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    std::string json;
    if (ctx != nullptr) {
        std::lock_guard<std::mutex> lock(ctx->mutex);
        json = ctx->document.manifestJson();
    }
    return env->NewStringUTF(json.c_str());
}

JNIEXPORT jboolean JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeExportArtdoc(
    JNIEnv* env, jobject /*thiz*/, jlong handle, jstring dest
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx || dest == nullptr) return JNI_FALSE;
    const std::string path = jstringToUtf(env, dest);
    std::lock_guard<std::mutex> lock(ctx->mutex);
    return ctx->document.exportArtdoc(path) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeExportPng(
    JNIEnv* env, jobject /*thiz*/, jlong handle, jstring dest
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx || dest == nullptr) return JNI_FALSE;
    const std::string path = jstringToUtf(env, dest);
    std::lock_guard<std::mutex> lock(ctx->mutex);
    return ctx->document.exportPng(path) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeExportDirectory(
    JNIEnv* env, jobject /*thiz*/, jlong /*handle*/, jstring directory, jstring dest
) {
    if (directory == nullptr || dest == nullptr) return JNI_FALSE;
    const std::string dir = jstringToUtf(env, directory);
    const std::string path = jstringToUtf(env, dest);
    return DocumentSerializer::exportDirectory(dir, path) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeImportArtdoc(
    JNIEnv* env, jobject /*thiz*/, jlong /*handle*/, jstring zipPath, jstring destDir
) {
    if (zipPath == nullptr || destDir == nullptr) return JNI_FALSE;
    return DocumentSerializer::importZip(jstringToUtf(env, zipPath), jstringToUtf(env, destDir)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeBeginImageImport(
    JNIEnv* env,
    jobject /*thiz*/,
    jlong /*handle*/,
    jstring directory,
    jint width,
    jint height,
    jfloat dpi,
    jstring profile,
    jstring title,
    jstring background,
    jint maxLayers
) {
    if (directory == nullptr || width <= 0 || height <= 0) return JNI_FALSE;
    DocumentManifest meta;
    meta.title = jstringToUtf(env, title);
    if (meta.title.empty()) meta.title = "Imported";
    meta.dpi = dpi > 1.f ? dpi : 144.f;
    meta.colorProfile = jstringToUtf(env, profile);
    if (meta.colorProfile.empty()) meta.colorProfile = "SRGB";
    meta.backgroundColor = jstringToUtf(env, background);
    if (meta.backgroundColor.empty()) meta.backgroundColor = "#F0EDEA";
    meta.maxLayers = static_cast<uint32_t>(std::max(1, static_cast<int>(maxLayers)));
    meta.width = static_cast<uint32_t>(width);
    meta.height = static_cast<uint32_t>(height);
    return DocumentSerializer::beginImageImport(jstringToUtf(env, directory), meta) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeImportImageTile(
    JNIEnv* env,
    jobject /*thiz*/,
    jlong /*handle*/,
    jint tx,
    jint ty,
    jint width,
    jint height,
    jbyteArray pixels
) {
    if (pixels == nullptr || width <= 0 || height <= 0 || width > 256 || height > 256) return JNI_FALSE;
    const jsize need = width * height * 4;
    if (env->GetArrayLength(pixels) < need) return JNI_FALSE;
    std::vector<uint8_t> rgba(static_cast<size_t>(need));
    env->GetByteArrayRegion(pixels, 0, need, reinterpret_cast<jbyte*>(rgba.data()));
    return DocumentSerializer::importImageTile(tx, ty, rgba.data(), width, height) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeFinishImageImport(
    JNIEnv* /*env*/, jobject /*thiz*/, jlong /*handle*/
) {
    DocumentSerializer::finishImageImport();
}

JNIEXPORT jintArray JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeRenderPreview(
    JNIEnv* env, jobject /*thiz*/, jlong handle, jint edge
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx || edge <= 0 || edge > 1024) return nullptr;
    std::vector<uint8_t> rgba;
    {
        std::lock_guard<std::mutex> lock(ctx->mutex);
        ctx->document.flushPendingSaves(nullptr, 0);
        rgba = ctx->document.renderPreviewRgba(edge);
    }
    if (rgba.size() != static_cast<size_t>(edge) * static_cast<size_t>(edge) * 4u) {
        return nullptr;
    }
    const jsize count = edge * edge;
    jintArray out = env->NewIntArray(count);
    if (out == nullptr) return nullptr;
    std::vector<jint> argb(static_cast<size_t>(count));
    for (jsize i = 0; i < count; ++i) {
        const uint8_t r = rgba[static_cast<size_t>(i) * 4u];
        const uint8_t g = rgba[static_cast<size_t>(i) * 4u + 1u];
        const uint8_t b = rgba[static_cast<size_t>(i) * 4u + 2u];
        const uint8_t a = rgba[static_cast<size_t>(i) * 4u + 3u];
        argb[static_cast<size_t>(i)] = (static_cast<jint>(a) << 24) |
            (static_cast<jint>(r) << 16) |
            (static_cast<jint>(g) << 8) |
            static_cast<jint>(b);
    }
    env->SetIntArrayRegion(out, 0, count, argb.data());
    return out;
}

JNIEXPORT jint JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeSampleColor(
    JNIEnv* /*env*/, jobject /*thiz*/, jlong handle, jfloat x, jfloat y
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return 0;
    float r = 0.f;
    float g = 0.f;
    float b = 0.f;
    float a = 1.f;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    if (!ctx->document.sampleLinear(x, y, r, g, b, a)) return 0;
    return linearPremulToArgb(r, g, b, a);
}

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeSetErasing(
    JNIEnv* /*env*/, jobject /*thiz*/, jlong handle, jboolean erasing
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    ctx->document.setErasing(erasing == JNI_TRUE);
}

JNIEXPORT jboolean JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeSetTitle(
    JNIEnv* env, jobject /*thiz*/, jlong handle, jstring title
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx || title == nullptr) return JNI_FALSE;
    const std::string text = jstringToUtf(env, title);
    std::lock_guard<std::mutex> lock(ctx->mutex);
    return ctx->document.setTitle(text) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeRenameLayer(
    JNIEnv* env, jobject /*thiz*/, jlong handle, jint layerId, jstring name
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx || name == nullptr) return JNI_FALSE;
    const std::string text = jstringToUtf(env, name);
    std::lock_guard<std::mutex> lock(ctx->mutex);
    return ctx->document.renameLayer(static_cast<uint32_t>(layerId), text) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jint JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeDuplicateLayer(
    JNIEnv* /*env*/, jobject /*thiz*/, jlong handle, jint layerId
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return 0;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    return static_cast<jint>(ctx->document.duplicateLayer(ctx->vulkan, static_cast<uint32_t>(layerId)));
}

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeSetAntPhase(
    JNIEnv*, jobject, jlong handle, jfloat phase
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    ctx->antPhase = phase;
}

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeSetGuide(
    JNIEnv*, jobject, jlong handle, jint mode, jboolean assisted
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    ctx->phase5.guideMode = static_cast<GuideMode>(std::clamp(mode, 0, 4));
    ctx->phase5.assisted = assisted == JNI_TRUE;
    ctx->guideSegments = ctx->phase5.guideLines(
        static_cast<float>(ctx->canvasWidthPx()),
        static_cast<float>(ctx->canvasHeightPx())
    );
}

JNIEXPORT jint JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeSelectionSegmentCount(
    JNIEnv*, jobject, jlong handle
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return 0;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    return static_cast<jint>(ctx->phase5.mask.segments().size() / 4u);
}

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeClearSelection(
    JNIEnv*, jobject, jlong handle
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    ctx->phase5.clearSelection(ctx->document);
}

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeInvertSelection(
    JNIEnv*, jobject, jlong handle
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    ctx->phase5.invertSelection(ctx->document);
}

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeSelectPolygon(
    JNIEnv* env, jobject, jlong handle, jfloatArray points, jint op
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx || points == nullptr) return;
    const jsize n = env->GetArrayLength(points);
    if (n < 6 || (n % 2) != 0) return;
    std::vector<float> raw(static_cast<size_t>(n));
    env->GetFloatArrayRegion(points, 0, n, raw.data());
    std::vector<MaskPoint> poly;
    poly.reserve(static_cast<size_t>(n / 2));
    for (jsize i = 0; i < n; i += 2) poly.push_back({raw[static_cast<size_t>(i)], raw[static_cast<size_t>(i + 1)]});
    std::lock_guard<std::mutex> lock(ctx->mutex);
    const auto combine = static_cast<MaskCombine>(std::clamp(op, 0, 2));
    ctx->phase5.selectPolygon(ctx->document, poly, combine);
}

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeSelectRect(
    JNIEnv*, jobject, jlong handle, jfloat x0, jfloat y0, jfloat x1, jfloat y1, jint op
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    ctx->phase5.selectRect(ctx->document, x0, y0, x1, y1, static_cast<MaskCombine>(std::clamp(op, 0, 2)));
}

JNIEXPORT jboolean JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeBeginFill(
    JNIEnv*, jobject, jlong handle, jfloat x, jfloat y, jfloat r, jfloat g, jfloat b, jfloat a, jfloat threshold
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return JNI_FALSE;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    if (!ctx->document.gpuReady()) return JNI_FALSE;
    const float alpha = std::clamp(a, 0.f, 1.f);
    Premul color{r * alpha, g * alpha, b * alpha, alpha};
    const bool ok = ctx->phase5.beginFill(
        ctx->document,
        ctx->vulkan,
        static_cast<int>(std::floor(x)),
        static_cast<int>(std::floor(y)),
        color,
        threshold
    );
    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativePreviewFill(
    JNIEnv*, jobject, jlong handle, jfloat threshold
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return JNI_FALSE;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    if (!ctx->document.gpuReady()) return JNI_FALSE;
    return ctx->phase5.previewFill(ctx->document, ctx->vulkan, threshold) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeCommitFill(
    JNIEnv*, jobject, jlong handle
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return JNI_FALSE;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    if (!ctx->document.gpuReady()) return JNI_FALSE;
    return ctx->phase5.commitFill(ctx->document, ctx->vulkan) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeCancelFill(
    JNIEnv*, jobject, jlong handle
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    if (ctx->document.gpuReady()) ctx->phase5.cancelFill(ctx->document, ctx->vulkan);
}

JNIEXPORT jboolean JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeBeginLiquify(
    JNIEnv*, jobject, jlong handle
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return JNI_FALSE;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    if (!ctx->document.gpuReady()) return JNI_FALSE;
    return ctx->phase5.beginLiquify(ctx->document, ctx->vulkan) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeDragLiquify(
    JNIEnv*, jobject, jlong handle, jint mode, jfloat x, jfloat y, jfloat dx, jfloat dy, jfloat radius, jfloat strength
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return JNI_FALSE;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    if (!ctx->document.gpuReady()) return JNI_FALSE;
    return ctx->phase5.dragLiquify(
               ctx->document,
               ctx->vulkan,
               static_cast<LiquifyMode>(std::clamp(mode, 0, 5)),
               x,
               y,
               dx,
               dy,
               radius,
               strength)
        ? JNI_TRUE
        : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeApplyLiquify(
    JNIEnv*, jobject, jlong handle
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return JNI_FALSE;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    if (!ctx->document.gpuReady()) return JNI_FALSE;
    return ctx->phase5.applyLiquify(ctx->document, ctx->vulkan) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeResetLiquify(
    JNIEnv*, jobject, jlong handle
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    if (ctx->document.gpuReady()) ctx->phase5.resetLiquify(ctx->document, ctx->vulkan);
}

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeCancelLiquify(
    JNIEnv*, jobject, jlong handle
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    if (ctx->document.gpuReady()) ctx->phase5.cancelLiquify(ctx->document, ctx->vulkan);
}

JNIEXPORT jboolean JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeBeginFilter(
    JNIEnv*, jobject, jlong handle
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return JNI_FALSE;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    if (!ctx->document.gpuReady()) return JNI_FALSE;
    return ctx->phase5.beginFilter(ctx->document, ctx->vulkan) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativePreviewFilter(
    JNIEnv*, jobject, jlong handle, jint kind, jfloat hue, jfloat sat, jfloat bri,
    jfloat shadows, jfloat mids, jfloat highs, jfloat blur, jfloat halftone, jfloat chroma
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return JNI_FALSE;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    if (!ctx->document.gpuReady()) return JNI_FALSE;
    FilterRequest request;
    request.kind = static_cast<uint32_t>(std::clamp(kind, 0, 3));
    request.hueDeg = hue;
    request.saturation = sat;
    request.brightness = bri;
    request.curveShadows = shadows;
    request.curveMids = mids;
    request.curveHighlights = highs;
    request.blurRadius = blur;
    request.halftoneCell = halftone;
    request.chromaPx = chroma;
    return ctx->phase5.previewFilter(ctx->document, ctx->vulkan, request) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeApplyFilter(
    JNIEnv*, jobject, jlong handle
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return JNI_FALSE;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    if (!ctx->document.gpuReady()) return JNI_FALSE;
    return ctx->phase5.applyFilter(ctx->document, ctx->vulkan) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeCancelFilter(
    JNIEnv*, jobject, jlong handle
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    if (ctx->document.gpuReady()) ctx->phase5.cancelFilter(ctx->document, ctx->vulkan);
}

JNIEXPORT jboolean JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeLockQuickShape(
    JNIEnv* env, jobject, jlong handle, jfloatArray points
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx || points == nullptr) return JNI_FALSE;
    const jsize n = env->GetArrayLength(points);
    if (n < 4 || (n % 2) != 0) return JNI_FALSE;
    std::vector<float> raw(static_cast<size_t>(n));
    env->GetFloatArrayRegion(points, 0, n, raw.data());
    std::lock_guard<std::mutex> lock(ctx->mutex);
    if (!ctx->phase5.lockShape(raw.data(), n / 2)) return JNI_FALSE;
    const float spacing = shapeSpacing(*ctx);
    const auto stamps = ctx->phase5.dragShape(raw[static_cast<size_t>(n - 2)], raw[static_cast<size_t>(n - 1)], spacing);
    paintLockedShape(*ctx, stamps);
    return JNI_TRUE;
}

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeDragQuickShape(
    JNIEnv*, jobject, jlong handle, jfloat x, jfloat y
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    if (!ctx->phase5.shapeLocked) return;
    paintLockedShape(*ctx, ctx->phase5.dragShape(x, y, shapeSpacing(*ctx)));
}

} // extern "C"
