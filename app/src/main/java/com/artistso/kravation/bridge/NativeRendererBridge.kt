package com.artistso.kravation.bridge

import android.content.res.AssetManager
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.FloatBuffer
import kotlin.math.pow

class NativeRendererBridge(assetManager: AssetManager) {
    companion object {
        init {
            System.loadLibrary("artengine_native")
        }

        // Stride: [x, y, pressure, tilt, orientation, isPredicted]
        const val FLOATS_PER_POINT = 6
        const val MAX_BATCH_POINTS = 1024

        private fun srgbChannelToLinear(c: Float): Float {
            val clamped = c.coerceIn(0f, 1f)
            return if (clamped <= 0.04045f) {
                clamped / 12.92f
            } else {
                ((clamped + 0.055f) / 1.055f).pow(2.4f)
            }
        }
    }

    private var nativeHandle: Long = nativeCreateEngine(assetManager)

    // Pre-allocated direct off-heap buffer used exclusively on the GL callback thread (zero GC)
    val glThreadPointBuffer: FloatBuffer = ByteBuffer
        .allocateDirect(MAX_BATCH_POINTS * FLOATS_PER_POINT * Float.SIZE_BYTES)
        .order(ByteOrder.nativeOrder())
        .asFloatBuffer()

    fun getGpuStatus(): String {
        val h = nativeHandle
        return if (h != 0L) nativeGetGpuStatus(h) else "Destroyed"
    }

    fun pullNativeDiagnostics(): String = nativePullDiagnostics()

    fun pullEngineSnapshot(): String {
        val h = nativeHandle
        return if (h != 0L) nativePullEngineSnapshot(h) else "renderer=destroyed\nvulkan=destroyed\n"
    }

    fun clearNativeDiagnostics() {
        nativeClearDiagnostics()
    }

    fun applyBrushPreset(
        baseRadiusPx: Float,
        spacingRatio: Float,
        grainScale: Float,
        grainTexturized: Boolean,
        followStrokeAngle: Boolean,
        pressureCurves: FloatArray,
        grainContrast: Float,
        grainBlend: Float,
        shapeId: Int,
        grainId: Int,
        srgbR: Float,
        srgbG: Float,
        srgbB: Float,
        opacity: Float,
    ) {
        val h = nativeHandle
        if (h != 0L && pressureCurves.size >= 8) {
            nativeApplyBrushPreset(
                h,
                baseRadiusPx,
                spacingRatio,
                grainScale,
                grainTexturized,
                followStrokeAngle,
                pressureCurves,
                grainContrast,
                grainBlend,
                shapeId,
                grainId,
                srgbChannelToLinear(srgbR),
                srgbChannelToLinear(srgbG),
                srgbChannelToLinear(srgbB),
                opacity
            )
        }
    }

    fun setViewport(
        canvasToScreen: FloatArray,
        screenToCanvas: FloatArray,
        viewWidth: Float,
        viewHeight: Float,
        canvasWidth: Float,
        canvasHeight: Float,
        tileOut: IntArray,
    ) {
        val h = nativeHandle
        if (h != 0L) {
            nativeSetViewport(
                h,
                canvasToScreen,
                screenToCanvas,
                viewWidth,
                viewHeight,
                canvasWidth,
                canvasHeight,
                tileOut
            )
        }
    }

    fun beginStrokeOnGlThread() {
        val h = nativeHandle
        if (h != 0L) {
            nativeBeginStroke(h)
        }
    }

    fun drawFrontBufferBatchOnGlThread(
        logicalWidth: Int,
        logicalHeight: Int,
        targetFboId: Int,
        bufferWidth: Int,
        bufferHeight: Int,
        transform: FloatArray,
        pointCount: Int
    ) {
        val h = nativeHandle
        if (h != 0L && pointCount > 0) {
            nativeDrawFrontBuffer(
                h,
                logicalWidth,
                logicalHeight,
                targetFboId,
                bufferWidth,
                bufferHeight,
                transform,
                glThreadPointBuffer,
                pointCount
            )
        }
    }

    fun commitStrokeAndDrawMultiBufferOnGlThread(
        logicalWidth: Int,
        logicalHeight: Int,
        targetFboId: Int,
        bufferWidth: Int,
        bufferHeight: Int,
        transform: FloatArray,
        hasActiveStrokeToCommit: Boolean
    ) {
        val h = nativeHandle
        if (h != 0L) {
            nativeCommitStrokeAndDrawMultiBuffer(
                h,
                logicalWidth,
                logicalHeight,
                targetFboId,
                bufferWidth,
                bufferHeight,
                transform,
                hasActiveStrokeToCommit
            )
        }
    }

    fun undoOnGlThread(): Boolean {
        val h = nativeHandle
        return h != 0L && nativeUndoStroke(h)
    }

    fun redoOnGlThread(): Boolean {
        val h = nativeHandle
        return h != 0L && nativeRedoStroke(h)
    }

    fun packHistoryCounts(): Int {
        val h = nativeHandle
        return if (h != 0L) nativePackHistoryCounts(h) else 0
    }

    fun cancelStrokeOnGlThread() {
        val h = nativeHandle
        if (h != 0L) {
            nativeCancelStrokeOnGlThread(h)
        }
    }

    fun clearCanvasOnGlThread() {
        val h = nativeHandle
        if (h != 0L) {
            nativeClearCanvasOnGlThread(h)
        }
    }

    fun releaseGlResourcesOnGlThread() {
        val h = nativeHandle
        if (h != 0L) {
            nativeReleaseGlResources(h)
        }
    }

    fun releaseEngine() {
        val h = nativeHandle
        if (h != 0L) {
            nativeHandle = 0L
            nativeDestroyEngine(h)
        }
    }

    private external fun nativeCreateEngine(assetManager: AssetManager): Long
    private external fun nativeGetGpuStatus(handle: Long): String
    private external fun nativePullDiagnostics(): String
    private external fun nativePullEngineSnapshot(handle: Long): String
    private external fun nativeClearDiagnostics()
    private external fun nativeApplyBrushPreset(
        handle: Long,
        baseRadiusPx: Float,
        spacingRatio: Float,
        grainScale: Float,
        grainTexturized: Boolean,
        followStrokeAngle: Boolean,
        curves: FloatArray,
        grainContrast: Float,
        grainBlend: Float,
        shapeId: Int,
        grainId: Int,
        linearR: Float,
        linearG: Float,
        linearB: Float,
        opacity: Float,
    )
    private external fun nativeSetViewport(
        handle: Long,
        canvasToScreen: FloatArray,
        screenToCanvas: FloatArray,
        viewWidth: Float,
        viewHeight: Float,
        canvasWidth: Float,
        canvasHeight: Float,
        tileOut: IntArray,
    )
    private external fun nativeBeginStroke(handle: Long)
    private external fun nativeDrawFrontBuffer(
        handle: Long,
        logicalWidth: Int,
        logicalHeight: Int,
        targetFboId: Int,
        bufferWidth: Int,
        bufferHeight: Int,
        transform: FloatArray,
        pointBuffer: FloatBuffer,
        pointCount: Int
    )
    private external fun nativeCommitStrokeAndDrawMultiBuffer(
        handle: Long,
        logicalWidth: Int,
        logicalHeight: Int,
        targetFboId: Int,
        bufferWidth: Int,
        bufferHeight: Int,
        transform: FloatArray,
        hasActiveStrokeToCommit: Boolean
    )
    private external fun nativeUndoStroke(handle: Long): Boolean
    private external fun nativeRedoStroke(handle: Long): Boolean
    private external fun nativePackHistoryCounts(handle: Long): Int
    private external fun nativeCancelStrokeOnGlThread(handle: Long)
    private external fun nativeClearCanvasOnGlThread(handle: Long)
    private external fun nativeReleaseGlResources(handle: Long)
    private external fun nativeDestroyEngine(handle: Long)
}
