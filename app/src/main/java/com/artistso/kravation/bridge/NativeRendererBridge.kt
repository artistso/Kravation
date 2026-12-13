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

    fun setBrushSrgbColorAndRadius(
        baseRadiusPx: Float,
        srgbR: Float,
        srgbG: Float,
        srgbB: Float,
        opacity: Float = 1.0f
    ) {
        val h = nativeHandle
        if (h != 0L) {
            nativeSetBrushParams(
                h,
                baseRadiusPx,
                srgbChannelToLinear(srgbR),
                srgbChannelToLinear(srgbG),
                srgbChannelToLinear(srgbB),
                opacity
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
    private external fun nativeSetBrushParams(
        handle: Long,
        baseRadiusPx: Float,
        linearR: Float,
        linearG: Float,
        linearB: Float,
        opacity: Float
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
    private external fun nativeCancelStrokeOnGlThread(handle: Long)
    private external fun nativeClearCanvasOnGlThread(handle: Long)
    private external fun nativeReleaseGlResources(handle: Long)
    private external fun nativeDestroyEngine(handle: Long)
}
