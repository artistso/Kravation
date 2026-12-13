#include "diag/diag_android.h"

#include <jni.h>
#include <android/asset_manager_jni.h>
#include <algorithm>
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

#define LOGI(...) KLOG_I("KravationJNI", __VA_ARGS__)
#define LOGE(...) KLOG_E("KravationJNI", __VA_ARGS__)

namespace {

constexpr int kFloatsPerPoint = 6; // [x, y, pressure, tilt, orientation, isPredicted]
constexpr size_t kMaxUndoStrokes = 24;

struct BrushStyle {
    BrushPreset preset{};
    float color[4] = {0.96f, 0.97f, 0.99f, 1.0f};
    float grainContrast = 0.45f;
    float grainBlend = 0.0f;
    int shapeId = 0;
    int grainId = 0;

    float masterOpacity() const { return color[3]; }
};

struct RecordedStroke {
    std::vector<BrushStampInstance> stamps;
    BrushStyle style;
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
    // Strokes that fell off the undo cap stay painted here so replay cannot erase them.
    SharedStrokeSurface historyBaseline;
    bool baselineHasContent = false;
    GlesStrokeRenderer glesRenderer;
    ViewportCamera camera;

    StrokeInterpolator spline;
    BrushStyle liveStyle{};
    BrushStyle strokeStyle{};
    bool strokeOpen = false;

    std::vector<RawStylusPoint> realPointScratch;
    std::vector<RawStylusPoint> predictedPointScratch;
    std::vector<BrushStampInstance> stampScratch;
    std::vector<BrushStampInstance> predictedStampScratch;
    std::vector<BrushStampInstance> currentStrokeStamps;

    // Phase 2 stroke log. Phase 3 replaces replay with the sparse-tile LZ4 undo stack.
    std::vector<RecordedStroke> undoStack;
    std::vector<RecordedStroke> redoStack;
    uint64_t committedStrokeCount = 0;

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

        const bool resized = activeStrokeSurface.width != 0 &&
            (activeStrokeSurface.width != logicalW || activeStrokeSurface.height != logicalH);
        const bool needsCreate = !hadCurrentContext || resized ||
            activeStrokeSurface.glFbo == 0 ||
            committedCanvasSurface.glTexture == 0 ||
            historyBaseline.glTexture == 0 ||
            activeStrokeSurface.width != logicalW ||
            activeStrokeSurface.height != logicalH;

        if (resized) {
            undoStack.clear();
            redoStack.clear();
            currentStrokeStamps.clear();
            spline.reset();
            baselineHasContent = false;
        }

        if (needsCreate) {
            vkCompositor.invalidateCachedFramebuffers(vulkan.device);
            if (!activeStrokeSurface.create(logicalW, logicalH, vulkan)) {
                return false;
            }
            if (!committedCanvasSurface.create(logicalW, logicalH, vulkan)) {
                return false;
            }
            if (!historyBaseline.create(logicalW, logicalH, vulkan)) {
                return false;
            }
            int clearFd = vkCompositor.clearCanvas(vulkan, committedCanvasSurface, -1);
            glesRenderer.waitOnVulkanFenceFd(clearFd);
            int baselineFd = vkCompositor.clearCanvas(vulkan, historyBaseline, -1);
            glesRenderer.waitOnVulkanFenceFd(baselineFd);
            baselineHasContent = false;
        }

        if (camera.canvasWidth != static_cast<float>(logicalW) ||
            camera.canvasHeight != static_cast<float>(logicalH)) {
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
                static_cast<float>(logicalW),
                static_cast<float>(logicalH)
            );
        }
        return true;
    }

    void rememberRealStamps(const std::vector<BrushStampInstance>& batch) {
        currentStrokeStamps.reserve(currentStrokeStamps.size() + batch.size());
        for (BrushStampInstance stamp : batch) {
            stamp.isPredicted = 0.0f;
            currentStrokeStamps.push_back(stamp);
        }
    }

    // Replays the undo stack into the committed canvas. Runs on the GL thread.
    // Phase 3 swaps this body for per-tile LZ4 deltas.
    bool replayUnlocked() {
        if (activeStrokeSurface.glFbo == 0 || committedCanvasSurface.vkImage == VK_NULL_HANDLE) {
            return false;
        }

        int eglFd = glesRenderer.exportCommitFenceFd();
        int vkDone = vkCompositor.clearCanvas(vulkan, committedCanvasSurface, eglFd);
        glesRenderer.waitOnVulkanFenceFd(vkDone);
        glesRenderer.clearFboTransparent(
            activeStrokeSurface.glFbo,
            activeStrokeSurface.width,
            activeStrokeSurface.height
        );

        if (baselineHasContent && historyBaseline.vkImage != VK_NULL_HANDLE) {
            int baselineFence = glesRenderer.exportCommitFenceFd();
            int baselineDone = vkCompositor.commitStroke(
                vulkan,
                historyBaseline,
                committedCanvasSurface,
                1.0f,
                baselineFence
            );
            glesRenderer.waitOnVulkanFenceFd(baselineDone);
        }

        float canvasOrtho[16];
        buildOrthoMatrix(
            canvasOrtho,
            0.0f,
            static_cast<float>(committedCanvasSurface.width),
            0.0f,
            static_cast<float>(committedCanvasSurface.height)
        );

        for (const RecordedStroke& stroke : undoStack) {
            if (stroke.stamps.empty()) {
                continue;
            }
            glesRenderer.renderRealStampsToStrokeSurface(
                activeStrokeSurface.glFbo,
                activeStrokeSurface.width,
                activeStrokeSurface.height,
                canvasOrtho,
                stroke.style.color,
                stroke.style.grainContrast,
                stroke.style.grainBlend,
                stroke.style.shapeId,
                stroke.style.grainId,
                stroke.stamps
            );
            int strokeFence = glesRenderer.exportCommitFenceFd();
            int strokeDone = vkCompositor.commitStroke(
                vulkan,
                activeStrokeSurface,
                committedCanvasSurface,
                stroke.style.masterOpacity(),
                strokeFence
            );
            glesRenderer.waitOnVulkanFenceFd(strokeDone);
            glesRenderer.clearFboTransparent(
                activeStrokeSurface.glFbo,
                activeStrokeSurface.width,
                activeStrokeSurface.height
            );
        }
        committedStrokeCount = undoStack.size();
        return true;
    }

    // Fold the oldest undo record into the baseline image, then drop its stamp list.
    // Replay starts from that image, so strokes past the cap stay on the canvas.
    bool bakeOldestStrokeIntoBaseline() {
        if (undoStack.empty() || historyBaseline.vkImage == VK_NULL_HANDLE || activeStrokeSurface.glFbo == 0) {
            return false;
        }
        const RecordedStroke& stroke = undoStack.front();
        if (!stroke.stamps.empty()) {
            float canvasOrtho[16];
            buildOrthoMatrix(
                canvasOrtho,
                0.0f,
                static_cast<float>(historyBaseline.width),
                0.0f,
                static_cast<float>(historyBaseline.height)
            );
            glesRenderer.clearFboTransparent(
                activeStrokeSurface.glFbo,
                activeStrokeSurface.width,
                activeStrokeSurface.height
            );
            glesRenderer.renderRealStampsToStrokeSurface(
                activeStrokeSurface.glFbo,
                activeStrokeSurface.width,
                activeStrokeSurface.height,
                canvasOrtho,
                stroke.style.color,
                stroke.style.grainContrast,
                stroke.style.grainBlend,
                stroke.style.shapeId,
                stroke.style.grainId,
                stroke.stamps
            );
            int fence = glesRenderer.exportCommitFenceFd();
            int done = vkCompositor.commitStroke(
                vulkan,
                activeStrokeSurface,
                historyBaseline,
                stroke.style.masterOpacity(),
                fence
            );
            glesRenderer.waitOnVulkanFenceFd(done);
            glesRenderer.clearFboTransparent(
                activeStrokeSurface.glFbo,
                activeStrokeSurface.width,
                activeStrokeSurface.height
            );
            baselineHasContent = true;
        }
        undoStack.erase(undoStack.begin());
        return true;
    }

    bool undoUnlocked() {
        if (strokeOpen || undoStack.empty()) {
            return false;
        }
        redoStack.push_back(std::move(undoStack.back()));
        undoStack.pop_back();
        bool ok = replayUnlocked();
        LOGI("Undo replay %s (%zu undo / %zu redo)", ok ? "ok" : "failed", undoStack.size(), redoStack.size());
        return ok;
    }

    bool redoUnlocked() {
        if (strokeOpen || redoStack.empty()) {
            return false;
        }
        undoStack.push_back(std::move(redoStack.back()));
        redoStack.pop_back();
        bool ok = replayUnlocked();
        LOGI("Redo replay %s (%zu undo / %zu redo)", ok ? "ok" : "failed", undoStack.size(), redoStack.size());
        return ok;
    }

    int packHistory() const {
        int undoCount = static_cast<int>(std::min(undoStack.size(), static_cast<size_t>(65535)));
        int redoCount = static_cast<int>(std::min(redoStack.size(), static_cast<size_t>(65535)));
        return undoCount | (redoCount << 16);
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
    std::snprintf(
        buf,
        sizeof(buf),
        "renderer=%s\n"
        "vulkan=%s\n"
        "gpu=%s\n"
        "descriptorIndexing=%d\n"
        "foreignQueue=%d\n"
        "gles=%s\n"
        "compositor=%s\n"
        "stroke=%s\n"
        "canvas=%ux%u\n"
        "undo=%zu\n"
        "redo=%zu\n"
        "committed=%llu\n",
        rendererStatus(*ctx),
        ctx->vulkanReady ? "ready" : "unavailable",
        ctx->vulkan.gpuName.c_str(),
        ctx->vulkan.hasDescriptorIndexing ? 1 : 0,
        ctx->vulkan.hasForeignQueueFamily ? 1 : 0,
        ctx->glesRenderer.isReady() ? "ready" : "idle",
        ctx->vkCompositor.isReady() ? "ready" : "idle",
        ctx->strokeOpen ? "open" : "idle",
        ctx->committedCanvasSurface.width,
        ctx->committedCanvasSurface.height,
        ctx->undoStack.size(),
        ctx->redoStack.size(),
        static_cast<unsigned long long>(ctx->committedStrokeCount)
    );
    return std::string(buf);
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
        if (pt.isPredicted > 0.5f) {
            ctx->predictedPointScratch.push_back(pt);
        } else {
            ctx->realPointScratch.push_back(pt);
        }
    }

    const BrushStyle& style = ctx->strokeOpen ? ctx->strokeStyle : ctx->liveStyle;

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

    float canvasOrtho[16];
    buildOrthoMatrix(
        canvasOrtho,
        0.0f,
        static_cast<float>(logicalWidth),
        0.0f,
        static_cast<float>(logicalHeight)
    );
    if (!ctx->stampScratch.empty()) {
        ctx->glesRenderer.renderRealStampsToStrokeSurface(
            ctx->activeStrokeSurface.glFbo,
            static_cast<uint32_t>(logicalWidth),
            static_cast<uint32_t>(logicalHeight),
            canvasOrtho,
            style.color,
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
        static_cast<uint32_t>(logicalWidth),
        static_cast<uint32_t>(logicalHeight),
        static_cast<GLuint>(targetFboId),
        static_cast<uint32_t>(bufferWidth),
        static_cast<uint32_t>(bufferHeight),
        frontMvp,
        style.masterOpacity(),
        style.color,
        style.grainContrast,
        style.grainBlend,
        style.shapeId,
        style.grainId,
        ctx->predictedStampScratch,
        nib.valid,
        nib.x,
        nib.y,
        nib.width,
        nib.height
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
        ctx->stampScratch.clear();
        ctx->spline.finishStroke(style.preset, ctx->stampScratch);
        if (!ctx->stampScratch.empty()) {
            float canvasOrtho[16];
            buildOrthoMatrix(
                canvasOrtho,
                0.0f,
                static_cast<float>(logicalWidth),
                0.0f,
                static_cast<float>(logicalHeight)
            );
            ctx->glesRenderer.renderRealStampsToStrokeSurface(
                ctx->activeStrokeSurface.glFbo,
                static_cast<uint32_t>(logicalWidth),
                static_cast<uint32_t>(logicalHeight),
                canvasOrtho,
                style.color,
                style.grainContrast,
                style.grainBlend,
                style.shapeId,
                style.grainId,
                ctx->stampScratch
            );
            ctx->rememberRealStamps(ctx->stampScratch);
        }

        if (!ctx->currentStrokeStamps.empty()) {
            RecordedStroke recorded;
            recorded.stamps.swap(ctx->currentStrokeStamps);
            recorded.style = style;
            ctx->undoStack.push_back(std::move(recorded));
            ctx->redoStack.clear();

            int eglFenceFd = ctx->glesRenderer.exportCommitFenceFd();
            int vkDoneFd = ctx->vkCompositor.commitStroke(
                ctx->vulkan,
                ctx->activeStrokeSurface,
                ctx->committedCanvasSurface,
                style.masterOpacity(),
                eglFenceFd
            );
            ctx->glesRenderer.waitOnVulkanFenceFd(vkDoneFd);
            ctx->glesRenderer.clearFboTransparent(
                ctx->activeStrokeSurface.glFbo,
                ctx->activeStrokeSurface.width,
                ctx->activeStrokeSurface.height
            );
            while (ctx->undoStack.size() > kMaxUndoStrokes) {
                if (!ctx->bakeOldestStrokeIntoBaseline()) {
                    break;
                }
            }
            ctx->committedStrokeCount++;
        }

        ctx->glesRenderer.clearFboTransparent(
            ctx->activeStrokeSurface.glFbo,
            ctx->activeStrokeSurface.width,
            ctx->activeStrokeSurface.height
        );
        ctx->strokeOpen = false;
        ctx->currentStrokeStamps.clear();
    }

    ctx->glesRenderer.renderCommittedCanvasToTarget(
        ctx->committedCanvasSurface.glTexture,
        static_cast<uint32_t>(logicalWidth),
        static_cast<uint32_t>(logicalHeight),
        static_cast<GLuint>(targetFboId),
        static_cast<uint32_t>(bufferWidth),
        static_cast<uint32_t>(bufferHeight),
        multiMvp,
        ctx->camera.currentScale()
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
    ctx->undoStack.clear();
    ctx->redoStack.clear();
    ctx->baselineHasContent = false;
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
    if (ctx->historyBaseline.vkImage != VK_NULL_HANDLE) {
        int eglFd = ctx->glesRenderer.exportCommitFenceFd();
        int vkDoneFd = ctx->vkCompositor.clearCanvas(
            ctx->vulkan,
            ctx->historyBaseline,
            eglFd
        );
        ctx->glesRenderer.waitOnVulkanFenceFd(vkDoneFd);
    }
    ctx->committedStrokeCount = 0;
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
    ctx->historyBaseline.destroy(ctx->vulkan.device);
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
        ctx->vkCompositor.destroy(ctx->vulkan.device);
        ctx->activeStrokeSurface.destroy(ctx->vulkan.device);
        ctx->committedCanvasSurface.destroy(ctx->vulkan.device);
        ctx->historyBaseline.destroy(ctx->vulkan.device);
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

} // extern "C"
