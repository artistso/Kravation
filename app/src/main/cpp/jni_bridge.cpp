#include <jni.h>
#include <android/asset_manager_jni.h>
#include <android/log.h>
#include <algorithm>
#include <cstring>
#include <mutex>
#include <vector>

#include "brush/brush_spline.h"
#include "core/vulkan_context.h"
#include "core/vulkan_stroke_compositor.h"
#include "gles/gles_stroke_renderer.h"
#include "interop/ahb_interop.h"

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "KravationJNI", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "KravationJNI", __VA_ARGS__)

namespace {

constexpr int kFloatsPerPoint = 6; // [x, y, pressure, tilt, orientation, isPredicted]

// Build column-major OpenGL orthographic matrix mapping [0..w] x [0..h] -> [-1..1]
void buildOrthoMatrix(float outM[16], float left, float right, float bottom, float top) {
    std::memset(outM, 0, 16 * sizeof(float));
    float rl = right - left;
    float tb = top - bottom;
    if (std::fabs(rl) < 1e-5f || std::fabs(tb) < 1e-5f) {
        outM[0] = 1.0f;
        outM[5] = 1.0f;
        outM[10] = 1.0f;
        outM[15] = 1.0f;
        return;
    }
    outM[0] = 2.0f / rl;
    outM[5] = 2.0f / tb;
    outM[10] = -1.0f;
    outM[12] = -(right + left) / rl;
    outM[13] = -(top + bottom) / tb;
    outM[15] = 1.0f;
}

// Column-major 4x4 matrix multiply: out = a * b
void multiplyMat4(float out[16], const float a[16], const float b[16]) {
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

    StrokeInterpolator spline;
    BrushPreset brushPreset{};
    float brushColorLinear[4] = {0.96f, 0.97f, 0.99f, 1.0f}; // Crisp Studio Chalk/Ink White
    float grainContrast = 1.15f;
    float grainBlend = 0.25f;

    std::vector<RawStylusPoint> realPointScratch;
    std::vector<BrushStampInstance> stampScratch;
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

        bool sizeChanged = (activeStrokeSurface.width != logicalW ||
                            activeStrokeSurface.height != logicalH ||
                            committedCanvasSurface.width != logicalW ||
                            committedCanvasSurface.height != logicalH);

        if (!hadCurrentContext || sizeChanged ||
            activeStrokeSurface.glFbo == 0 || committedCanvasSurface.glTexture == 0) {
            vkCompositor.invalidateCachedFramebuffers(vulkan.device);
            if (!activeStrokeSurface.create(logicalW, logicalH, vulkan)) {
                return false;
            }
            if (!committedCanvasSurface.create(logicalW, logicalH, vulkan)) {
                return false;
            }
            int clearFd = vkCompositor.clearCanvas(vulkan, committedCanvasSurface, -1);
            glesRenderer.waitOnVulkanFenceFd(clearFd);
        }
        return true;
    }
};

} // namespace

extern "C" {

JNIEXPORT jlong JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeCreateEngine(
    JNIEnv* env,
    jobject /*thiz*/,
    jobject jAssetManager
) {
    auto* ctx = new ArtEngineContext();
    ctx->realPointScratch.reserve(256);
    ctx->stampScratch.reserve(1024);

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

JNIEXPORT void JNICALL
Java_com_artistso_kravation_bridge_NativeRendererBridge_nativeSetBrushParams(
    JNIEnv* env,
    jobject /*thiz*/,
    jlong handle,
    jfloat baseRadiusPx,
    jfloat linearR,
    jfloat linearG,
    jfloat linearB,
    jfloat opacity
) {
    auto* ctx = reinterpret_cast<ArtEngineContext*>(handle);
    if (!ctx) return;
    std::lock_guard<std::mutex> lock(ctx->mutex);
    ctx->brushPreset.baseRadius = std::clamp(baseRadiusPx, 2.0f, 160.0f);
    ctx->brushColorLinear[0] = std::clamp(linearR, 0.0f, 1.0f);
    ctx->brushColorLinear[1] = std::clamp(linearG, 0.0f, 1.0f);
    ctx->brushColorLinear[2] = std::clamp(linearB, 0.0f, 1.0f);
    ctx->brushColorLinear[3] = std::clamp(opacity, 0.02f, 1.0f);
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

    float viewTransform[16];
    env->GetFloatArrayRegion(transformArr, 0, 16, viewTransform);

    ctx->realPointScratch.clear();
    for (int i = 0; i < pointCount; ++i) {
        const float* p = rawFloats + (i * kFloatsPerPoint);
        bool isPredicted = (p[5] > 0.5f);
        if (!isPredicted) {
            ctx->realPointScratch.push_back(RawStylusPoint{
                .x = p[0],
                .y = p[1],
                .pressure = p[2],
                .tilt = p[3],
                .orientation = p[4],
            });
        }
    }

    if (ctx->realPointScratch.empty()) {
        return;
    }

    ctx->stampScratch.clear();
    ctx->spline.appendPoints(
        ctx->realPointScratch.data(),
        ctx->realPointScratch.size(),
        ctx->brushPreset,
        ctx->stampScratch
    );

    if (ctx->stampScratch.empty()) {
        return;
    }

    float logicalOrtho[16];
    buildOrthoMatrix(
        logicalOrtho,
        0.0f,
        static_cast<float>(logicalWidth),
        0.0f,
        static_cast<float>(logicalHeight)
    );

    float frontOrtho[16];
    buildOrthoMatrix(
        frontOrtho,
        0.0f,
        static_cast<float>(bufferWidth),
        0.0f,
        static_cast<float>(bufferHeight)
    );
    float frontMvp[16];
    multiplyMat4(frontMvp, frontOrtho, viewTransform);

    ctx->glesRenderer.renderStampBatch(
        ctx->activeStrokeSurface.glFbo,
        static_cast<uint32_t>(logicalWidth),
        static_cast<uint32_t>(logicalHeight),
        logicalOrtho,
        static_cast<GLuint>(targetFboId),
        static_cast<uint32_t>(bufferWidth),
        static_cast<uint32_t>(bufferHeight),
        frontMvp,
        ctx->brushColorLinear,
        ctx->grainContrast,
        ctx->grainBlend,
        ctx->stampScratch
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

    float viewTransform[16];
    env->GetFloatArrayRegion(transformArr, 0, 16, viewTransform);

    float multiOrtho[16];
    buildOrthoMatrix(
        multiOrtho,
        0.0f,
        static_cast<float>(bufferWidth),
        0.0f,
        static_cast<float>(bufferHeight)
    );
    float multiMvp[16];
    multiplyMat4(multiMvp, multiOrtho, viewTransform);

    if (hasActiveStrokeToCommit) {
        // 1. Flush terminal Catmull-Rom spline segment into activeStrokeSurface.glFbo
        ctx->stampScratch.clear();
        ctx->spline.finishStroke(ctx->brushPreset, ctx->stampScratch);
        if (!ctx->stampScratch.empty()) {
            float logicalOrtho[16];
            buildOrthoMatrix(
                logicalOrtho,
                0.0f,
                static_cast<float>(logicalWidth),
                0.0f,
                static_cast<float>(logicalHeight)
            );
            ctx->glesRenderer.renderStampBatch(
                ctx->activeStrokeSurface.glFbo,
                static_cast<uint32_t>(logicalWidth),
                static_cast<uint32_t>(logicalHeight),
                logicalOrtho,
                static_cast<GLuint>(targetFboId),
                static_cast<uint32_t>(bufferWidth),
                static_cast<uint32_t>(bufferHeight),
                multiMvp,
                ctx->brushColorLinear,
                ctx->grainContrast,
                ctx->grainBlend,
                ctx->stampScratch
            );
        }

        // 2. Export Android native fence FD from OpenGL ES -> import into Vulkan -> composite zero-copy
        int eglFenceFd = ctx->glesRenderer.exportCommitFenceFd();
        int vkDoneFd = ctx->vkCompositor.commitStroke(
            ctx->vulkan,
            ctx->activeStrokeSurface,
            ctx->committedCanvasSurface,
            eglFenceFd
        );

        // 3. GPU-wait in OpenGL ES on Vulkan's exported sync FD, then clear activeStrokeSurface for next stroke
        ctx->glesRenderer.waitOnVulkanFenceFd(vkDoneFd);
        ctx->glesRenderer.clearFboTransparent(
            ctx->activeStrokeSurface.glFbo,
            ctx->activeStrokeSurface.width,
            ctx->activeStrokeSurface.height
        );
        ctx->committedStrokeCount++;
    }

    // 4. Present the persistent Vulkan-composited canvas onto GLFrontBufferedRenderer's multi-buffered layer
    ctx->glesRenderer.renderCommittedCanvasToTarget(
        ctx->committedCanvasSurface.glTexture,
        static_cast<uint32_t>(logicalWidth),
        static_cast<uint32_t>(logicalHeight),
        static_cast<GLuint>(targetFboId),
        static_cast<uint32_t>(bufferWidth),
        static_cast<uint32_t>(bufferHeight),
        multiMvp
    );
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
