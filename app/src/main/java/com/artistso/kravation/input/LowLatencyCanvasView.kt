package com.artistso.kravation.input

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Rect
import android.os.Build
import android.view.InputDevice
import android.view.MotionEvent
import android.view.SurfaceView
import androidx.graphics.lowlatency.BufferInfo
import androidx.graphics.lowlatency.GLFrontBufferedRenderer
import androidx.graphics.opengl.egl.EGLManager
import androidx.input.motionprediction.MotionEventPredictor
import com.artistso.kravation.bridge.NativeRendererBridge
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/**
 * Pre-allocated zero-GC ring-buffer slot transporting batched stylus samples
 * from the UI input thread to GLFrontBufferedRenderer's GL thread without heap allocation.
 */
class StrokeBatchSlot(maxPointsPerBatch: Int = 128) {
    val packedFloats = FloatArray(maxPointsPerBatch * NativeRendererBridge.FLOATS_PER_POINT)

    @Volatile
    var pointCount: Int = 0

    @Volatile
    var isStrokeStart: Boolean = false

    fun reset(strokeStart: Boolean) {
        pointCount = 0
        isStrokeStart = strokeStart
    }

    fun appendPoint(
        x: Float,
        y: Float,
        pressure: Float,
        tilt: Float,
        orientation: Float,
        isPredicted: Boolean
    ) {
        val maxPoints = packedFloats.size / NativeRendererBridge.FLOATS_PER_POINT
        if (pointCount >= maxPoints) return
        val base = pointCount * NativeRendererBridge.FLOATS_PER_POINT
        packedFloats[base] = x
        packedFloats[base + 1] = y
        packedFloats[base + 2] = pressure
        packedFloats[base + 3] = tilt
        packedFloats[base + 4] = orientation
        packedFloats[base + 5] = if (isPredicted) 1.0f else 0.0f
        pointCount++
    }
}

class LowLatencyCanvasView(
    context: Context,
    private val nativeBridge: NativeRendererBridge
) : SurfaceView(context) {

    companion object {
        private const val RING_SLOT_COUNT = 64
        private const val RING_MASK = RING_SLOT_COUNT - 1
    }

    private val predictor: MotionEventPredictor = MotionEventPredictor.newInstance(this)

    // Pre-allocated fixed ring pool of batch slots (zero allocations during 240Hz-360Hz drawing)
    private val slotRing = Array(RING_SLOT_COUNT) { StrokeBatchSlot() }
    private var nextSlotIndex = 0

    // Reusable empty list for backdrop / clear multi-buffered redraws
    private val emptyBatchList: List<StrokeBatchSlot> = emptyList()

    @Volatile
    var stylusOnlyMode: Boolean = false

    private var activePointerId: Int = MotionEvent.INVALID_POINTER_ID
    private var activeStrokeIsStylus: Boolean = false
    private var isDrawingStroke: Boolean = false

    private val systemGestureExclusionRect = Rect()
    private val exclusionRectList = listOf(systemGestureExclusionRect)

    private val frontBufferCallback = object : GLFrontBufferedRenderer.Callback<StrokeBatchSlot> {
        override fun onDrawFrontBufferedLayer(
            eglManager: EGLManager,
            width: Int,
            height: Int,
            bufferInfo: BufferInfo,
            transform: FloatArray,
            param: StrokeBatchSlot
        ) {
            if (param.isStrokeStart) {
                nativeBridge.beginStrokeOnGlThread()
            }
            val count = param.pointCount.coerceAtMost(NativeRendererBridge.MAX_BATCH_POINTS)
            if (count <= 0) return

            val floatCount = count * NativeRendererBridge.FLOATS_PER_POINT
            val directBuf = nativeBridge.glThreadPointBuffer
            directBuf.clear()
            directBuf.put(param.packedFloats, 0, floatCount)
            directBuf.position(0)

            nativeBridge.drawFrontBufferBatchOnGlThread(
                logicalWidth = width,
                logicalHeight = height,
                targetFboId = bufferInfo.frameBufferId,
                bufferWidth = bufferInfo.width,
                bufferHeight = bufferInfo.height,
                transform = transform,
                pointCount = count
            )
        }

        override fun onDrawMultiBufferedLayer(
            eglManager: EGLManager,
            width: Int,
            height: Int,
            bufferInfo: BufferInfo,
            transform: FloatArray,
            params: Collection<StrokeBatchSlot>
        ) {
            // params is non-empty when triggered via commit() after an active stroke,
            // and empty when triggered via renderMultiBufferedLayer(emptyList()) for initial/clear redraw.
            val hasActiveStrokeToCommit = params.isNotEmpty()
            nativeBridge.commitStrokeAndDrawMultiBufferOnGlThread(
                logicalWidth = width,
                logicalHeight = height,
                targetFboId = bufferInfo.frameBufferId,
                bufferWidth = bufferInfo.width,
                bufferHeight = bufferInfo.height,
                transform = transform,
                hasActiveStrokeToCommit = hasActiveStrokeToCommit
            )
        }
    }

    private var frontBufferedRenderer: GLFrontBufferedRenderer<StrokeBatchSlot>? =
        GLFrontBufferedRenderer(this, frontBufferCallback)

    init {
        // Request unbuffered 240Hz-360Hz stylus dispatch without waiting for Choreographer vsync
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            requestUnbufferedDispatch(InputDevice.SOURCE_CLASS_POINTER)
        }
        isFocusable = true
        isFocusableInTouchMode = true
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        super.onSizeChanged(w, h, oldw, oldh)
        if (w > 0 && h > 0) {
            // Prevent Android edge-swipe back navigation from stealing strokes near tablet borders
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                systemGestureExclusionRect.set(0, 0, w, h)
                systemGestureExclusionRects = exclusionRectList
            }
            // Paint initial dark studio canvas onto multi-buffered layer
            frontBufferedRenderer?.renderMultiBufferedLayer(emptyBatchList)
        }
    }

    private fun acquireSlot(strokeStart: Boolean): StrokeBatchSlot {
        val slot = slotRing[nextSlotIndex and RING_MASK]
        nextSlotIndex++
        slot.reset(strokeStart)
        return slot
    }

    private fun isStylusTool(toolType: Int): Boolean {
        return toolType == MotionEvent.TOOL_TYPE_STYLUS ||
            toolType == MotionEvent.TOOL_TYPE_ERASER
    }

    @SuppressLint("ClickableViewAccessibility")
    override fun onTouchEvent(event: MotionEvent): Boolean {
        val renderer = frontBufferedRenderer ?: return false

        // Android 13+ hardware palm rejection sets FLAG_CANCELED on ACTION_CANCEL / ACTION_POINTER_UP
        val isHardwarePalmCanceled =
            event.actionMasked == MotionEvent.ACTION_CANCEL ||
                (event.flags and MotionEvent.FLAG_CANCELED) != 0

        if (isHardwarePalmCanceled) {
            if (isDrawingStroke) {
                cancelActiveStroke(renderer)
            }
            return true
        }

        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                if (Build.VERSION.SDK_INT < Build.VERSION_CODES.R) {
                    requestUnbufferedDispatch(event)
                }
                val toolType = event.getToolType(0)
                val isStylus = isStylusTool(toolType)
                if (stylusOnlyMode && !isStylus) {
                    return handleMultiTouchGestures(event)
                }

                activePointerId = event.getPointerId(0)
                activeStrokeIsStylus = isStylus
                isDrawingStroke = true

                predictor.record(event)
                val slot = acquireSlot(strokeStart = true)
                slot.appendPoint(
                    x = event.x,
                    y = event.y,
                    pressure = normalizePressure(event.pressure, isStylus),
                    tilt = event.getAxisValue(MotionEvent.AXIS_TILT),
                    orientation = event.getAxisValue(MotionEvent.AXIS_ORIENTATION),
                    isPredicted = false
                )
                renderer.renderFrontBufferedLayer(slot)
                return true
            }

            MotionEvent.ACTION_POINTER_DOWN -> {
                val actionIdx = event.actionIndex
                val newToolType = event.getToolType(actionIdx)
                if (isDrawingStroke && !activeStrokeIsStylus) {
                    if (isStylusTool(newToolType)) {
                        // Stylus touched down while a palm/finger was resting: cancel finger & switch to stylus
                        cancelActiveStroke(renderer)
                        activePointerId = event.getPointerId(actionIdx)
                        activeStrokeIsStylus = true
                        isDrawingStroke = true
                        val slot = acquireSlot(strokeStart = true)
                        slot.appendPoint(
                            x = event.getX(actionIdx),
                            y = event.getY(actionIdx),
                            pressure = normalizePressure(event.getPressure(actionIdx), true),
                            tilt = event.getAxisValue(MotionEvent.AXIS_TILT, actionIdx),
                            orientation = event.getAxisValue(MotionEvent.AXIS_ORIENTATION, actionIdx),
                            isPredicted = false
                        )
                        renderer.renderFrontBufferedLayer(slot)
                    } else if (event.pointerCount >= 2) {
                        // Multi-finger touch started (2-finger pan/zoom/undo gesture territory): cancel accidental single-finger dot
                        cancelActiveStroke(renderer)
                        return handleMultiTouchGestures(event)
                    }
                }
                return true
            }

            MotionEvent.ACTION_MOVE -> {
                if (!isDrawingStroke) {
                    return handleMultiTouchGestures(event)
                }
                val ptrIdx = event.findPointerIndex(activePointerId)
                if (ptrIdx < 0) {
                    return true
                }

                predictor.record(event)
                val slot = acquireSlot(strokeStart = false)

                // 1. Drain all high-frequency historical samples (240Hz-360Hz S Pen / USI)
                val histCount = event.historySize
                for (h in 0 until histCount) {
                    slot.appendPoint(
                        x = event.getHistoricalX(ptrIdx, h),
                        y = event.getHistoricalY(ptrIdx, h),
                        pressure = normalizePressure(event.getHistoricalPressure(ptrIdx, h), activeStrokeIsStylus),
                        tilt = event.getHistoricalAxisValue(MotionEvent.AXIS_TILT, ptrIdx, h),
                        orientation = event.getHistoricalAxisValue(MotionEvent.AXIS_ORIENTATION, ptrIdx, h),
                        isPredicted = false
                    )
                }

                // 2. Append current sample
                slot.appendPoint(
                    x = event.getX(ptrIdx),
                    y = event.getY(ptrIdx),
                    pressure = normalizePressure(event.getPressure(ptrIdx), activeStrokeIsStylus),
                    tilt = event.getAxisValue(MotionEvent.AXIS_TILT, ptrIdx),
                    orientation = event.getAxisValue(MotionEvent.AXIS_ORIENTATION, ptrIdx),
                    isPredicted = false
                )

                // 3. Query Kalman motion predictor and recycle temporary predicted MotionEvent
                val predictedEvent = predictor.predict()
                if (predictedEvent != null) {
                    val predIdx = predictedEvent.findPointerIndex(activePointerId)
                    if (predIdx >= 0) {
                        slot.appendPoint(
                            x = predictedEvent.getX(predIdx),
                            y = predictedEvent.getY(predIdx),
                            pressure = normalizePressure(predictedEvent.getPressure(predIdx), activeStrokeIsStylus),
                            tilt = predictedEvent.getAxisValue(MotionEvent.AXIS_TILT, predIdx),
                            orientation = predictedEvent.getAxisValue(MotionEvent.AXIS_ORIENTATION, predIdx),
                            isPredicted = true
                        )
                    }
                    predictedEvent.recycle()
                }

                renderer.renderFrontBufferedLayer(slot)
                return true
            }

            MotionEvent.ACTION_POINTER_UP -> {
                if (!isDrawingStroke) return true
                val liftedId = event.getPointerId(event.actionIndex)
                if (liftedId == activePointerId) {
                    finishActiveStroke(event, event.actionIndex, renderer)
                }
                return true
            }

            MotionEvent.ACTION_UP -> {
                if (!isDrawingStroke) return true
                val ptrIdx = event.findPointerIndex(activePointerId).coerceAtLeast(0)
                finishActiveStroke(event, ptrIdx, renderer)
                return true
            }
        }
        return true
    }

    private fun normalizePressure(rawPressure: Float, isStylus: Boolean): Float {
        return if (isStylus) {
            if (rawPressure > 0.001f) rawPressure.coerceIn(0.02f, 1.0f) else 0.55f
        } else {
            // Capacitive finger sensors often report constant 1.0 or 0.0; keep natural mid-weight ink
            if (rawPressure in 0.05f..0.95f) rawPressure else 0.65f
        }
    }

    private fun finishActiveStroke(
        event: MotionEvent,
        ptrIdx: Int,
        renderer: GLFrontBufferedRenderer<StrokeBatchSlot>
    ) {
        val slot = acquireSlot(strokeStart = false)
        slot.appendPoint(
            x = event.getX(ptrIdx),
            y = event.getY(ptrIdx),
            pressure = normalizePressure(event.getPressure(ptrIdx), activeStrokeIsStylus),
            tilt = event.getAxisValue(MotionEvent.AXIS_TILT, ptrIdx),
            orientation = event.getAxisValue(MotionEvent.AXIS_ORIENTATION, ptrIdx),
            isPredicted = false
        )
        renderer.renderFrontBufferedLayer(slot)
        renderer.commit()

        isDrawingStroke = false
        activePointerId = MotionEvent.INVALID_POINTER_ID
        activeStrokeIsStylus = false
    }

    private fun cancelActiveStroke(renderer: GLFrontBufferedRenderer<StrokeBatchSlot>) {
        isDrawingStroke = false
        activePointerId = MotionEvent.INVALID_POINTER_ID
        activeStrokeIsStylus = false
        renderer.cancel()
        renderer.execute {
            nativeBridge.cancelStrokeOnGlThread()
        }
    }

    private fun handleMultiTouchGestures(@Suppress("UNUSED_PARAMETER") event: MotionEvent): Boolean {
        // Phase 2 hook: 2-finger pan/zoom/rotate affine camera & 2/3-finger undo/redo taps
        return true
    }

    fun clearCanvas() {
        val renderer = frontBufferedRenderer ?: return
        isDrawingStroke = false
        activePointerId = MotionEvent.INVALID_POINTER_ID
        renderer.cancel()
        renderer.execute {
            nativeBridge.clearCanvasOnGlThread()
        }
        renderer.clear()
        renderer.renderMultiBufferedLayer(emptyBatchList)
    }

    fun release() {
        val renderer = frontBufferedRenderer ?: return
        frontBufferedRenderer = null
        val latch = CountDownLatch(1)
        renderer.execute {
            nativeBridge.releaseGlResourcesOnGlThread()
        }
        renderer.release(cancelPending = true) {
            latch.countDown()
        }
        latch.await(300, TimeUnit.MILLISECONDS)
    }
}
