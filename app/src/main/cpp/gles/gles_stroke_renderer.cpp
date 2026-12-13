#include "gles/gles_stroke_renderer.h"

#include "diag/diag_android.h"

#include <unistd.h>
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#define LOGI(...) KLOG_I("GlesStrokeRenderer", __VA_ARGS__)
#define LOGE(...) KLOG_E("GlesStrokeRenderer", __VA_ARGS__)

#ifndef EGL_SYNC_NATIVE_FENCE_ANDROID
#define EGL_SYNC_NATIVE_FENCE_ANDROID 0x3144
#endif
#ifndef EGL_SYNC_NATIVE_FENCE_FD_ANDROID
#define EGL_SYNC_NATIVE_FENCE_FD_ANDROID 0x3145
#endif

namespace {

std::string loadTextAsset(AAssetManager* mgr, const char* path) {
    if (!mgr) return {};
    AAsset* asset = AAssetManager_open(mgr, path, AASSET_MODE_BUFFER);
    if (!asset) {
        LOGE("Failed to open shader asset: %s", path);
        return {};
    }
    off_t len = AAsset_getLength(asset);
    std::string out(static_cast<size_t>(std::max<off_t>(0, len)), '\0');
    if (len > 0) {
        AAsset_read(asset, out.data(), static_cast<size_t>(len));
    }
    AAsset_close(asset);
    return out;
}

GLuint compileGlShader(GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetShaderInfoLog(s, sizeof(log), nullptr, log);
        LOGE("Shader compile error: %s", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

GLuint linkGlProgram(const char* vertSrc, const char* fragSrc) {
    GLuint vs = compileGlShader(GL_VERTEX_SHADER, vertSrc);
    GLuint fs = compileGlShader(GL_FRAGMENT_SHADER, fragSrc);
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return 0;
    }

    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint linked = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[1024];
        glGetProgramInfoLog(prog, sizeof(log), nullptr, log);
        LOGE("Program link error: %s", log);
        glDeleteProgram(prog);
        return 0;
    }
    return prog;
}

float hashGridPeriodic(int x, int y, int period, uint32_t seed) {
    int px = ((x % period) + period) % period;
    int py = ((y % period) + period) % period;
    uint32_t h = static_cast<uint32_t>(px) * 374761393u +
                 static_cast<uint32_t>(py) * 668265263u +
                 seed * 2246822519u;
    h = (h ^ (h >> 13u)) * 1274126177u;
    h ^= (h >> 16u);
    return static_cast<float>(h & 0xFFFFu) / 65535.0f;
}

float samplePeriodicValueNoise(float u, float v, int freq, uint32_t seed) {
    float gx = u * static_cast<float>(freq);
    float gy = v * static_cast<float>(freq);
    int x0 = static_cast<int>(std::floor(gx));
    int y0 = static_cast<int>(std::floor(gy));
    float fx = gx - static_cast<float>(x0);
    float fy = gy - static_cast<float>(y0);
    float sx = fx * fx * (3.0f - 2.0f * fx);
    float sy = fy * fy * (3.0f - 2.0f * fy);

    float n00 = hashGridPeriodic(x0, y0, freq, seed);
    float n10 = hashGridPeriodic(x0 + 1, y0, freq, seed);
    float n01 = hashGridPeriodic(x0, y0 + 1, freq, seed);
    float n11 = hashGridPeriodic(x0 + 1, y0 + 1, freq, seed);

    float nx0 = n00 + sx * (n10 - n00);
    float nx1 = n01 + sx * (n11 - n01);
    return nx0 + sy * (nx1 - nx0);
}

float smoothstep01(float t) {
    float x = std::clamp(t, 0.0f, 1.0f);
    return x * x * (3.0f - 2.0f * x);
}

void uploadR8(GLuint tex, int dim, const uint8_t* pixels, bool repeat) {
    glBindTexture(GL_TEXTURE_2D, tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, dim, dim, 0, GL_RED, GL_UNSIGNED_BYTE, pixels);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    GLint wrap = repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
}

} // namespace

bool GlesStrokeRenderer::isContextCurrent() const {
    EGLContext cur = eglGetCurrentContext();
    return cur != EGL_NO_CONTEXT && cur == boundEglContext_ && stampProgram_ != 0;
}

void GlesStrokeRenderer::createProceduralBrushTextures() {
    constexpr int kShapeDim = 128;
    std::vector<uint8_t> studio(kShapeDim * kShapeDim);
    std::vector<uint8_t> soft(kShapeDim * kShapeDim);
    std::vector<uint8_t> charcoal(kShapeDim * kShapeDim);

    for (int y = 0; y < kShapeDim; ++y) {
        for (int x = 0; x < kShapeDim; ++x) {
            float nx = ((static_cast<float>(x) + 0.5f) / static_cast<float>(kShapeDim)) * 2.0f - 1.0f;
            float ny = ((static_cast<float>(y) + 0.5f) / static_cast<float>(kShapeDim)) * 2.0f - 1.0f;
            float r = std::hypot(nx, ny);

            float studioT = std::clamp((0.98f - r) / (0.98f - 0.72f), 0.0f, 1.0f);
            studio[y * kShapeDim + x] = static_cast<uint8_t>(std::lround(smoothstep01(studioT) * 255.0f));

            float softMask = std::exp(-r * r * 3.4f);
            float softEdge = 1.0f - smoothstep01((r - 0.92f) / 0.18f);
            soft[y * kShapeDim + x] = static_cast<uint8_t>(
                std::lround(std::clamp(softMask * softEdge, 0.0f, 1.0f) * 255.0f)
            );

            float n = hashGridPeriodic(x, y, kShapeDim, 19u);
            float edge = 0.78f + 0.16f * n;
            float charcoalT = std::clamp((edge - r) / 0.22f, 0.0f, 1.0f);
            float charcoalMask = smoothstep01(charcoalT) * (0.72f + 0.28f * n);
            charcoal[y * kShapeDim + x] = static_cast<uint8_t>(
                std::lround(std::clamp(charcoalMask, 0.0f, 1.0f) * 255.0f)
            );
        }
    }

    glGenTextures(kShapeCount, shapeTextures_);
    uploadR8(shapeTextures_[0], kShapeDim, studio.data(), false);
    uploadR8(shapeTextures_[1], kShapeDim, soft.data(), false);
    uploadR8(shapeTextures_[2], kShapeDim, charcoal.data(), false);

    constexpr int kGrainDim = 256;
    std::vector<uint8_t> paper(kGrainDim * kGrainDim);
    std::vector<uint8_t> tooth(kGrainDim * kGrainDim);
    for (int y = 0; y < kGrainDim; ++y) {
        for (int x = 0; x < kGrainDim; ++x) {
            float u = static_cast<float>(x) / static_cast<float>(kGrainDim);
            float v = static_cast<float>(y) / static_cast<float>(kGrainDim);
            float fine = 0.45f * samplePeriodicValueNoise(u, v, 32, 11u) +
                         0.35f * samplePeriodicValueNoise(u, v, 64, 37u) +
                         0.20f * samplePeriodicValueNoise(u, v, 128, 73u);
            float paperV = 0.78f + 0.22f * fine;
            paper[y * kGrainDim + x] = static_cast<uint8_t>(
                std::lround(std::clamp(paperV, 0.0f, 1.0f) * 255.0f)
            );

            float coarse = 0.55f * samplePeriodicValueNoise(u, v, 8, 5u) +
                           0.30f * samplePeriodicValueNoise(u, v, 16, 41u) +
                           0.15f * samplePeriodicValueNoise(u, v, 32, 91u);
            float toothV = 0.28f + 0.72f * coarse;
            tooth[y * kGrainDim + x] = static_cast<uint8_t>(
                std::lround(std::clamp(toothV, 0.0f, 1.0f) * 255.0f)
            );
        }
    }

    glGenTextures(kGrainCount, grainTextures_);
    uploadR8(grainTextures_[0], kGrainDim, paper.data(), true);
    uploadR8(grainTextures_[1], kGrainDim, tooth.data(), true);
}

bool GlesStrokeRenderer::ensureInitialized(AAssetManager* assetManager) {
    EGLContext currentCtx = eglGetCurrentContext();
    if (currentCtx == EGL_NO_CONTEXT) {
        LOGE("ensureInitialized called without current EGLContext");
        return false;
    }

    if (currentCtx == boundEglContext_ && stampProgram_ != 0 && blitProgram_ != 0) {
        return true;
    }

    boundEglContext_ = currentCtx;
    stampProgram_ = 0;
    blitProgram_ = 0;

    pfnEglCreateSyncKHR_ = reinterpret_cast<PFNEGLCREATESYNCKHRPROC>(
        eglGetProcAddress("eglCreateSyncKHR"));
    pfnEglDestroySyncKHR_ = reinterpret_cast<PFNEGLDESTROYSYNCKHRPROC>(
        eglGetProcAddress("eglDestroySyncKHR"));
    pfnEglDupNativeFenceFDANDROID_ = reinterpret_cast<PFNEGLDUPNATIVEFENCEFDANDROIDPROC>(
        eglGetProcAddress("eglDupNativeFenceFDANDROID"));
    pfnEglWaitSyncKHR_ = reinterpret_cast<PFNEGLWAITSYNCKHRPROC>(
        eglGetProcAddress("eglWaitSyncKHR"));
    pfnEglClientWaitSyncKHR_ = reinterpret_cast<PFNEGLCLIENTWAITSYNCKHRPROC>(
        eglGetProcAddress("eglClientWaitSyncKHR"));

    std::string stampVert = loadTextAsset(assetManager, "shaders/brush_stamp.vert");
    std::string stampFrag = loadTextAsset(assetManager, "shaders/brush_stamp.frag");
    std::string blitVert = loadTextAsset(assetManager, "shaders/canvas_blit.vert");
    std::string blitFrag = loadTextAsset(assetManager, "shaders/canvas_blit.frag");

    if (stampVert.empty() || stampFrag.empty() || blitVert.empty() || blitFrag.empty()) {
        return false;
    }

    stampProgram_ = linkGlProgram(stampVert.c_str(), stampFrag.c_str());
    blitProgram_ = linkGlProgram(blitVert.c_str(), blitFrag.c_str());
    if (!stampProgram_ || !blitProgram_) {
        return false;
    }
    std::string antsVert = loadTextAsset(assetManager, "shaders/marching_ants.vert");
    std::string antsFrag = loadTextAsset(assetManager, "shaders/marching_ants.frag");
    if (!antsVert.empty() && !antsFrag.empty()) {
        antsProgram_ = linkGlProgram(antsVert.c_str(), antsFrag.c_str());
        if (antsProgram_ != 0) {
            locAntsView_ = glGetUniformLocation(antsProgram_, "uViewProjMatrix");
            locAntsPhase_ = glGetUniformLocation(antsProgram_, "uPhase");
            locAntsDashed_ = glGetUniformLocation(antsProgram_, "uDashed");
            glGenVertexArrays(1, &antsVao_);
            glGenBuffers(1, &antsVbo_);
            glBindVertexArray(antsVao_);
            glBindBuffer(GL_ARRAY_BUFFER, antsVbo_);
            glEnableVertexAttribArray(0);
            glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(float) * 2, nullptr);
            glBindVertexArray(0);
        }
    }

    locStampViewProj_ = glGetUniformLocation(stampProgram_, "uViewProjMatrix");
    locStampCanvasSize_ = glGetUniformLocation(stampProgram_, "uCanvasSize");
    locStampBrushColor_ = glGetUniformLocation(stampProgram_, "uBrushColor");
    locStampShapeTex_ = glGetUniformLocation(stampProgram_, "uShapeTex");
    locStampGrainTex_ = glGetUniformLocation(stampProgram_, "uGrainTex");
    locStampGrainContrast_ = glGetUniformLocation(stampProgram_, "uGrainContrast");
    locStampGrainBlend_ = glGetUniformLocation(stampProgram_, "uGrainBlend");

    locBlitViewProj_ = glGetUniformLocation(blitProgram_, "uViewProjMatrix");
    locBlitCanvasSize_ = glGetUniformLocation(blitProgram_, "uCanvasSize");
    locBlitCanvasTex_ = glGetUniformLocation(blitProgram_, "uCanvasTex");
    locBlitIsolate_ = glGetUniformLocation(blitProgram_, "uIsolateOpacity");
    locBlitZoom_ = glGetUniformLocation(blitProgram_, "uZoomScale");

    const float stampQuadVerts[8] = {-1.f, -1.f, 1.f, -1.f, -1.f, 1.f, 1.f, 1.f};
    glGenVertexArrays(1, &stampVao_);
    glBindVertexArray(stampVao_);

    glGenBuffers(1, &stampQuadVbo_);
    glBindBuffer(GL_ARRAY_BUFFER, stampQuadVbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(stampQuadVerts), stampQuadVerts, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);

    glGenBuffers(1, &stampInstanceVbo_);
    glBindBuffer(GL_ARRAY_BUFFER, stampInstanceVbo_);
    glBufferData(GL_ARRAY_BUFFER, 2048 * sizeof(BrushStampInstance), nullptr, GL_STREAM_DRAW);

    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(BrushStampInstance), reinterpret_cast<void*>(0));
    glVertexAttribDivisor(1, 1);

    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, sizeof(BrushStampInstance), reinterpret_cast<void*>(16));
    glVertexAttribDivisor(2, 1);

    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 1, GL_FLOAT, GL_FALSE, sizeof(BrushStampInstance), reinterpret_cast<void*>(32));
    glVertexAttribDivisor(3, 1);

    const float blitQuadVerts[8] = {0.f, 0.f, 1.f, 0.f, 0.f, 1.f, 1.f, 1.f};
    glGenVertexArrays(1, &blitVao_);
    glBindVertexArray(blitVao_);

    glGenBuffers(1, &blitQuadVbo_);
    glBindBuffer(GL_ARRAY_BUFFER, blitQuadVbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(blitQuadVerts), blitQuadVerts, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);

    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    createProceduralBrushTextures();
    LOGI("GlesStrokeRenderer initialized (3 shapes, 2 grains) on EGLContext=%p", currentCtx);
    return true;
}

void GlesStrokeRenderer::bindBrushTextures(int shapeId, int grainId) {
    int shape = std::clamp(shapeId, 0, kShapeCount - 1);
    int grain = std::clamp(grainId, 0, kGrainCount - 1);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, shapeTextures_[shape]);
    glUniform1i(locStampShapeTex_, 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, grainTextures_[grain]);
    glUniform1i(locStampGrainTex_, 1);
}

void GlesStrokeRenderer::drawInstances(
    GLuint targetFbo,
    uint32_t viewportW,
    uint32_t viewportH,
    const float viewProj[16],
    const float linearRgbaColor[4],
    float grainContrast,
    float grainBlend,
    int shapeId,
    int grainId,
    const BrushStampInstance* stamps,
    size_t stampCount
) {
    if (stamps == nullptr || stampCount == 0 || stampProgram_ == 0) {
        return;
    }

    glBindFramebuffer(GL_FRAMEBUFFER, targetFbo);
    glViewport(0, 0, static_cast<GLsizei>(viewportW), static_cast<GLsizei>(viewportH));
    glUseProgram(stampProgram_);
    glBindVertexArray(stampVao_);

    glBindBuffer(GL_ARRAY_BUFFER, stampInstanceVbo_);
    size_t byteSize = stampCount * sizeof(BrushStampInstance);
    glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(byteSize), nullptr, GL_STREAM_DRAW);
    glBufferSubData(GL_ARRAY_BUFFER, 0, static_cast<GLsizeiptr>(byteSize), stamps);

    glUniformMatrix4fv(locStampViewProj_, 1, GL_FALSE, viewProj);
    glUniform2f(locStampCanvasSize_, static_cast<float>(viewportW), static_cast<float>(viewportH));
    glUniform4fv(locStampBrushColor_, 1, linearRgbaColor);
    glUniform1f(locStampGrainContrast_, grainContrast);
    glUniform1f(locStampGrainBlend_, grainBlend);
    bindBrushTextures(shapeId, grainId);

    glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, static_cast<GLsizei>(stampCount));
    glBindVertexArray(0);
}

void GlesStrokeRenderer::renderRealStampsToStrokeSurface(
    GLuint sharedStrokeFbo,
    uint32_t logicalW,
    uint32_t logicalH,
    const float canvasOrtho[16],
    const float linearRgbaColor[4],
    float grainContrast,
    float grainBlend,
    int shapeId,
    int grainId,
    const std::vector<BrushStampInstance>& realStamps
) {
    if (realStamps.empty() || sharedStrokeFbo == 0 || stampProgram_ == 0) {
        return;
    }
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_BLEND);
    glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    drawInstances(
        sharedStrokeFbo,
        logicalW,
        logicalH,
        canvasOrtho,
        linearRgbaColor,
        grainContrast,
        grainBlend,
        shapeId,
        grainId,
        realStamps.data(),
        realStamps.size()
    );
}

void GlesStrokeRenderer::presentActiveStrokeToFrontBuffer(
    GLuint strokeTexture,
    uint32_t logicalW,
    uint32_t logicalH,
    GLuint frontTargetFbo,
    uint32_t frontBufferW,
    uint32_t frontBufferH,
    const float frontViewProj[16],
    float isolateOpacity,
    const float linearRgbaColor[4],
    float grainContrast,
    float grainBlend,
    int shapeId,
    int grainId,
    const std::vector<BrushStampInstance>& predictedStamps,
        bool scissorPredicted,
    int scissorX,
    int scissorY,
    int scissorW,
    int scissorH,
    bool eraseToBackground,
    GLuint committedCanvasTexture
) {
    glBindFramebuffer(GL_FRAMEBUFFER, frontTargetFbo);
    glViewport(0, 0, static_cast<GLsizei>(frontBufferW), static_cast<GLsizei>(frontBufferH));
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    auto blitLayer = [&](GLuint texture, float isolate) {
        if (texture == 0 || blitProgram_ == 0 || logicalW == 0 || logicalH == 0) return;
        glEnable(GL_BLEND);
        glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        glUseProgram(blitProgram_);
        glBindVertexArray(blitVao_);
        glUniformMatrix4fv(locBlitViewProj_, 1, GL_FALSE, frontViewProj);
        glUniform2f(locBlitCanvasSize_, static_cast<float>(logicalW), static_cast<float>(logicalH));
        glUniform1f(locBlitIsolate_, isolate);
        glUniform1f(locBlitZoom_, 0.0f);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, texture);
        glUniform1i(locBlitCanvasTex_, 0);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glBindVertexArray(0);
    };

    // Eraser dabs are paper-colored. Lay the committed canvas down first so source-over
    // paints the background through the stroke instead of a colored mark.
    if (eraseToBackground) {
        blitLayer(committedCanvasTexture, 1.0f);
    }
    blitLayer(strokeTexture, isolateOpacity);

    if (!predictedStamps.empty() && scissorPredicted && scissorW > 0 && scissorH > 0) {
        glEnable(GL_BLEND);
        glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        glEnable(GL_SCISSOR_TEST);
        glScissor(scissorX, scissorY, scissorW, scissorH);
        drawInstances(
            frontTargetFbo,
            frontBufferW,
            frontBufferH,
            frontViewProj,
            linearRgbaColor,
            grainContrast,
            grainBlend,
            shapeId,
            grainId,
            predictedStamps.data(),
            predictedStamps.size()
        );
        glDisable(GL_SCISSOR_TEST);
    }
}

void GlesStrokeRenderer::renderCommittedCanvasToTarget(
    GLuint committedCanvasTexId,
    uint32_t logicalW,
    uint32_t logicalH,
    GLuint multiTargetFbo,
    uint32_t multiBufferW,
    uint32_t multiBufferH,
    const float multiViewProjMatrix[16],
    float zoomScale,
    const float* antSegments,
    int antSegmentCount,
    float antPhase,
    const float* guideSegments,
    int guideSegmentCount
) {
    glBindFramebuffer(GL_FRAMEBUFFER, multiTargetFbo);
    glViewport(0, 0, static_cast<GLsizei>(multiBufferW), static_cast<GLsizei>(multiBufferH));
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_SCISSOR_TEST);

    glClearColor(0.078f, 0.086f, 0.106f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    if (committedCanvasTexId == 0 || blitProgram_ == 0) {
        return;
    }

    glEnable(GL_BLEND);
    glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

    glUseProgram(blitProgram_);
    glBindVertexArray(blitVao_);
    glUniformMatrix4fv(locBlitViewProj_, 1, GL_FALSE, multiViewProjMatrix);
    glUniform2f(locBlitCanvasSize_, static_cast<float>(logicalW), static_cast<float>(logicalH));
    glUniform1f(locBlitIsolate_, 1.0f);
    glUniform1f(locBlitZoom_, zoomScale);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, committedCanvasTexId);
    glUniform1i(locBlitCanvasTex_, 0);

    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glBindVertexArray(0);

    if (antsProgram_ != 0 && antsVao_ != 0) {
        glUseProgram(antsProgram_);
        glBindVertexArray(antsVao_);
        glUniformMatrix4fv(locAntsView_, 1, GL_FALSE, multiViewProjMatrix);
        glUniform1f(locAntsPhase_, antPhase);
        auto drawLines = [&](const float* xy, int segments, int dashed) {
            if (xy == nullptr || segments <= 0) return;
            glUniform1i(locAntsDashed_, dashed);
            glBindBuffer(GL_ARRAY_BUFFER, antsVbo_);
            glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(segments * 4 * sizeof(float)), xy, GL_STREAM_DRAW);
            glDrawArrays(GL_LINES, 0, segments * 2);
        };
        drawLines(guideSegments, guideSegmentCount, 0);
        drawLines(antSegments, antSegmentCount, 1);
        glBindVertexArray(0);
    }
}

int GlesStrokeRenderer::exportCommitFenceFd() {
    if (!pfnEglCreateSyncKHR_ || !pfnEglDupNativeFenceFDANDROID_ || !pfnEglDestroySyncKHR_) {
        glFlush();
        return -1;
    }

    EGLDisplay dpy = eglGetCurrentDisplay();
    if (dpy == EGL_NO_DISPLAY) {
        glFlush();
        return -1;
    }

    EGLSyncKHR sync = pfnEglCreateSyncKHR_(dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, nullptr);
    if (sync == EGL_NO_SYNC_KHR) {
        glFlush();
        return -1;
    }

    glFlush();
    int fenceFd = pfnEglDupNativeFenceFDANDROID_(dpy, sync);
    pfnEglDestroySyncKHR_(dpy, sync);
    return fenceFd;
}

void GlesStrokeRenderer::waitOnVulkanFenceFd(int syncFd) {
    if (syncFd < 0) {
        return;
    }

    EGLDisplay dpy = eglGetCurrentDisplay();
    if (dpy == EGL_NO_DISPLAY || !pfnEglCreateSyncKHR_ || !pfnEglDestroySyncKHR_) {
        close(syncFd);
        return;
    }

    EGLint attrs[] = {
        EGL_SYNC_NATIVE_FENCE_FD_ANDROID, syncFd,
        EGL_NONE,
    };
    EGLSyncKHR sync = pfnEglCreateSyncKHR_(dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, attrs);
    if (sync == EGL_NO_SYNC_KHR) {
        close(syncFd);
        return;
    }

    if (pfnEglWaitSyncKHR_) {
        pfnEglWaitSyncKHR_(dpy, sync, 0);
    } else if (pfnEglClientWaitSyncKHR_) {
        pfnEglClientWaitSyncKHR_(dpy, sync, EGL_SYNC_FLUSH_COMMANDS_BIT_KHR, EGL_FOREVER_KHR);
    }
    pfnEglDestroySyncKHR_(dpy, sync);
}

void GlesStrokeRenderer::clearFboTransparent(GLuint fbo, uint32_t w, uint32_t h) {
    if (fbo == 0) return;
    GLint prevFbo = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);

    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(0, 0, static_cast<GLsizei>(w), static_cast<GLsizei>(h));
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));
}

void GlesStrokeRenderer::destroyGl() {
    if (eglGetCurrentContext() != EGL_NO_CONTEXT && eglGetCurrentContext() == boundEglContext_) {
        glDeleteTextures(kShapeCount, shapeTextures_);
        glDeleteTextures(kGrainCount, grainTextures_);
        if (stampInstanceVbo_) glDeleteBuffers(1, &stampInstanceVbo_);
        if (stampQuadVbo_) glDeleteBuffers(1, &stampQuadVbo_);
        if (stampVao_) glDeleteVertexArrays(1, &stampVao_);
        if (stampProgram_) glDeleteProgram(stampProgram_);
        if (blitQuadVbo_) glDeleteBuffers(1, &blitQuadVbo_);
        if (blitVao_) glDeleteVertexArrays(1, &blitVao_);
        if (blitProgram_) glDeleteProgram(blitProgram_);
        if (antsProgram_) glDeleteProgram(antsProgram_);
        if (antsVbo_) glDeleteBuffers(1, &antsVbo_);
        if (antsVao_) glDeleteVertexArrays(1, &antsVao_);
    }

    for (int i = 0; i < kShapeCount; ++i) shapeTextures_[i] = 0;
    for (int i = 0; i < kGrainCount; ++i) grainTextures_[i] = 0;
    stampInstanceVbo_ = 0;
    stampQuadVbo_ = 0;
    stampVao_ = 0;
    stampProgram_ = 0;
    blitQuadVbo_ = 0;
    blitVao_ = 0;
    blitProgram_ = 0;
    antsProgram_ = 0;
    antsVbo_ = 0;
    antsVao_ = 0;
    boundEglContext_ = EGL_NO_CONTEXT;
}
