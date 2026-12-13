#pragma once

#include <android/asset_manager.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl32.h>
#include <cstdint>
#include <vector>

#include "brush/brush_spline.h"

class GlesStrokeRenderer {
private:
    EGLContext boundEglContext_ = EGL_NO_CONTEXT;

    // Brush instanced stamp pipeline
    GLuint stampProgram_ = 0;
    GLuint stampVao_ = 0;
    GLuint stampQuadVbo_ = 0;
    GLuint stampInstanceVbo_ = 0;
    GLint locStampViewProj_ = -1;
    GLint locStampCanvasSize_ = -1;
    GLint locStampBrushColor_ = -1;
    GLint locStampShapeTex_ = -1;
    GLint locStampGrainTex_ = -1;
    GLint locStampGrainContrast_ = -1;
    GLint locStampGrainBlend_ = -1;

    // Committed canvas blit pipeline
    GLuint blitProgram_ = 0;
    GLuint blitVao_ = 0;
    GLuint blitQuadVbo_ = 0;
    GLint locBlitViewProj_ = -1;
    GLint locBlitCanvasSize_ = -1;
    GLint locBlitCanvasTex_ = -1;

    // Default procedural brush Shape (R8) & Paper Grain (R8 repeat) textures
    GLuint defaultShapeTex_ = 0;
    GLuint defaultGrainTex_ = 0;

    // EGL_ANDROID_native_fence_sync entrypoints
    PFNEGLCREATESYNCKHRPROC pfnEglCreateSyncKHR_ = nullptr;
    PFNEGLDESTROYSYNCKHRPROC pfnEglDestroySyncKHR_ = nullptr;
    PFNEGLDUPNATIVEFENCEFDANDROIDPROC pfnEglDupNativeFenceFDANDROID_ = nullptr;
    PFNEGLWAITSYNCKHRPROC pfnEglWaitSyncKHR_ = nullptr;
    PFNEGLCLIENTWAITSYNCKHRPROC pfnEglClientWaitSyncKHR_ = nullptr;

    void createProceduralBrushTextures();

public:
    bool ensureInitialized(AAssetManager* assetManager);
    bool isContextCurrent() const;

    // Draws incremental stamps into both SharedStrokeSurface (glFbo) and GLFrontBufferedRenderer target FBO
    void renderStampBatch(
        GLuint sharedStrokeFbo,
        uint32_t logicalW,
        uint32_t logicalH,
        const float logicalOrthoMatrix[16],
        GLuint frontTargetFbo,
        uint32_t frontBufferW,
        uint32_t frontBufferH,
        const float frontViewProjMatrix[16],
        const float linearRgbaColor[4],
        float grainContrast,
        float grainBlend,
        const std::vector<BrushStampInstance>& realStamps
    );

    // Renders dark studio backdrop + committed Vulkan RGBA16F canvas texture into multi-buffered FBO
    void renderCommittedCanvasToTarget(
        GLuint committedCanvasTexId,
        uint32_t logicalW,
        uint32_t logicalH,
        GLuint multiTargetFbo,
        uint32_t multiBufferW,
        uint32_t multiBufferH,
        const float multiViewProjMatrix[16]
    );

    // Flushes GLES commands and exports an Android sync FD for Vulkan's importEglFenceIntoSemaphore()
    int exportCommitFenceFd();

    // Imports and GPU-waits on a Vulkan exported native fence FD
    void waitOnVulkanFenceFd(int syncFd);

    void clearFboTransparent(GLuint fbo, uint32_t w, uint32_t h);
    void destroyGl();
};
