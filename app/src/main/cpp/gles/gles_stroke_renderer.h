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

    GLuint blitProgram_ = 0;
    GLuint blitVao_ = 0;
    GLuint blitQuadVbo_ = 0;
    GLuint antsProgram_ = 0;
    GLuint antsVao_ = 0;
    GLuint antsVbo_ = 0;
    GLint locAntsView_ = -1;
    GLint locAntsPhase_ = -1;
    GLint locAntsDashed_ = -1;
    GLint locBlitViewProj_ = -1;
    GLint locBlitCanvasSize_ = -1;
    GLint locBlitCanvasTex_ = -1;
    GLint locBlitIsolate_ = -1;
    GLint locBlitZoom_ = -1;

    static constexpr int kShapeCount = 3;
    static constexpr int kGrainCount = 2;
    GLuint shapeTextures_[kShapeCount] = {};
    GLuint grainTextures_[kGrainCount] = {};

    PFNEGLCREATESYNCKHRPROC pfnEglCreateSyncKHR_ = nullptr;
    PFNEGLDESTROYSYNCKHRPROC pfnEglDestroySyncKHR_ = nullptr;
    PFNEGLDUPNATIVEFENCEFDANDROIDPROC pfnEglDupNativeFenceFDANDROID_ = nullptr;
    PFNEGLWAITSYNCKHRPROC pfnEglWaitSyncKHR_ = nullptr;
    PFNEGLCLIENTWAITSYNCKHRPROC pfnEglClientWaitSyncKHR_ = nullptr;

    void createProceduralBrushTextures();
    void bindBrushTextures(int shapeId, int grainId);
    void drawInstances(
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
    );

public:
    bool ensureInitialized(AAssetManager* assetManager);
    bool isContextCurrent() const;
    bool isReady() const { return stampProgram_ != 0; }

    // Real stamps accumulate coverage in SharedStrokeSurface. Master opacity is not applied here.
    void renderRealStampsToStrokeSurface(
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
    );

    // Rebuilds the front buffer from the stroke surface (opacity applied once) and, if present,
    // draws predicted nibs inside a tight scissor. Predicted stamps never touch the stroke FBO.
    void presentActiveStrokeToFrontBuffer(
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
    );

    void renderCommittedCanvasToTarget(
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
    );

    int exportCommitFenceFd();
    void waitOnVulkanFenceFd(int syncFd);
    void clearFboTransparent(GLuint fbo, uint32_t w, uint32_t h);
    void destroyGl();
};
