package com.artistso.kravation.input

import android.graphics.Matrix
import android.os.SystemClock
import android.view.MotionEvent
import kotlin.math.abs
import kotlin.math.atan2
import kotlin.math.hypot
import kotlin.math.min

/**
 * Unified finger state machine for 2-finger pan, pinch-zoom, and rotation.
 * 2-finger tap undoes, 3-finger tap redoes, and a quick inward pinch fits the canvas.
 * Stylus input never reaches this class.
 */
class ViewportGestureController(
    private val onTransformChanged: (canvasToScreen: Matrix, screenToCanvas: Matrix) -> Unit,
    private val onUndoTriggered: () -> Unit,
    private val onRedoTriggered: () -> Unit,
    private val onFitToScreenTriggered: () -> Unit,
    private val tapSlopPx: Float = 28f,
) {
    val canvasToScreenMatrix = Matrix()
    val screenToCanvasMatrix = Matrix()

    private val matrixValues = FloatArray(9)

    private var isTransforming = false
    private var prevMidX = 0f
    private var prevMidY = 0f
    private var prevSpan = 0f
    private var prevAngle = 0f

    private var maxFingerCountInGesture = 0
    private var gestureStartTimeMs = 0L
    private var totalFingerMovementPx = 0f
    private var initialPinchSpan = 0f
    private var rotationSnapLatched = false

    private var viewWidth = 0f
    private var viewHeight = 0f
    private var canvasWidth = 0f
    private var canvasHeight = 0f

    val zoomScale: Float
        get() = currentScale()

    val rotationDegrees: Float
        get() = currentRotationDeg()

    fun setTargetSizes(viewW: Float, viewH: Float, canvasW: Float, canvasH: Float) {
        viewWidth = viewW
        viewHeight = viewH
        canvasWidth = canvasW
        canvasHeight = canvasH
    }

    fun cancelGesture() {
        isTransforming = false
        maxFingerCountInGesture = 0
        initialPinchSpan = 0f
        totalFingerMovementPx = 0f
        rotationSnapLatched = false
    }

    fun disarmTap() {
        totalFingerMovementPx = tapSlopPx + 64f
    }

    fun fitToScreen() {
        if (viewWidth <= 1f || viewHeight <= 1f || canvasWidth <= 1f || canvasHeight <= 1f) {
            canvasToScreenMatrix.reset()
        } else {
            val scale = min(viewWidth / canvasWidth, viewHeight / canvasHeight)
                .coerceIn(MIN_ZOOM, MAX_ZOOM)
            val tx = (viewWidth - canvasWidth * scale) * 0.5f
            val ty = (viewHeight - canvasHeight * scale) * 0.5f
            canvasToScreenMatrix.setScale(scale, scale)
            canvasToScreenMatrix.postTranslate(tx, ty)
        }
        rotationSnapLatched = false
        publishTransform()
    }

    fun onFingerTouchEvent(event: MotionEvent): Boolean {
        val pointerCount = event.pointerCount
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                maxFingerCountInGesture = 1
                gestureStartTimeMs = SystemClock.uptimeMillis()
                totalFingerMovementPx = 0f
                isTransforming = false
                initialPinchSpan = 0f
                rotationSnapLatched = false
            }

            MotionEvent.ACTION_POINTER_DOWN -> {
                if (pointerCount > maxFingerCountInGesture) {
                    maxFingerCountInGesture = pointerCount
                }
                if (pointerCount == 2) {
                    beginTwoFingerTransform(event)
                }
            }

            MotionEvent.ACTION_MOVE -> {
                if (pointerCount >= 2) {
                    if (!isTransforming) {
                        beginTwoFingerTransform(event)
                    }
                    updateTwoFingerTransform(event)
                }
            }

            MotionEvent.ACTION_POINTER_UP -> {
                if (pointerCount - 1 == 2) {
                    val upIndex = event.actionIndex
                    val idx0 = if (upIndex == 0) 1 else 0
                    val idx1 = if (upIndex <= 1) 2 else 1
                    prevMidX = (event.getX(idx0) + event.getX(idx1)) * 0.5f
                    prevMidY = (event.getY(idx0) + event.getY(idx1)) * 0.5f
                    prevSpan = hypot(
                        event.getX(idx1) - event.getX(idx0),
                        event.getY(idx1) - event.getY(idx0)
                    )
                    prevAngle = atan2(
                        event.getY(idx1) - event.getY(idx0),
                        event.getX(idx1) - event.getX(idx0)
                    )
                } else {
                    isTransforming = false
                }
            }

            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                val duration = SystemClock.uptimeMillis() - gestureStartTimeMs
                val isUp = event.actionMasked == MotionEvent.ACTION_UP
                if (isUp &&
                    duration <= TAP_MAX_DURATION_MS &&
                    totalFingerMovementPx <= tapSlopPx
                ) {
                    when (maxFingerCountInGesture) {
                        2 -> onUndoTriggered()
                        3 -> onRedoTriggered()
                    }
                } else if (isUp &&
                    initialPinchSpan > 0f &&
                    prevSpan / initialPinchSpan < QUICK_PINCH_RATIO &&
                    duration < QUICK_PINCH_MAX_MS
                ) {
                    onFitToScreenTriggered()
                }
                isTransforming = false
                maxFingerCountInGesture = 0
                initialPinchSpan = 0f
                rotationSnapLatched = false
            }
        }
        return true
    }

    private fun beginTwoFingerTransform(event: MotionEvent) {
        isTransforming = true
        val x0 = event.getX(0)
        val y0 = event.getY(0)
        val x1 = event.getX(1)
        val y1 = event.getY(1)
        prevMidX = (x0 + x1) * 0.5f
        prevMidY = (y0 + y1) * 0.5f
        prevSpan = hypot(x1 - x0, y1 - y0).coerceAtLeast(1f)
        prevAngle = atan2(y1 - y0, x1 - x0)
        if (initialPinchSpan == 0f) {
            initialPinchSpan = prevSpan
        }
    }

    private fun updateTwoFingerTransform(event: MotionEvent) {
        val x0 = event.getX(0)
        val y0 = event.getY(0)
        val x1 = event.getX(1)
        val y1 = event.getY(1)
        val midX = (x0 + x1) * 0.5f
        val midY = (y0 + y1) * 0.5f
        val span = hypot(x1 - x0, y1 - y0).coerceAtLeast(1f)
        val angle = atan2(y1 - y0, x1 - x0)

        val dx = midX - prevMidX
        val dy = midY - prevMidY
        val spanDelta = abs(span - prevSpan)
        var rawDeltaDeg = Math.toDegrees((angle - prevAngle).toDouble()).toFloat()
        while (rawDeltaDeg > 180f) rawDeltaDeg -= 360f
        while (rawDeltaDeg < -180f) rawDeltaDeg += 360f
        val arcPx = abs(rawDeltaDeg) * (Math.PI.toFloat() / 180f) * prevSpan
        // Pinch and twist barely move the midpoint. Count them or a quick pinch
        // is classified as a two-finger tap and undoes instead of fitting.
        totalFingerMovementPx += hypot(dx, dy) + spanDelta + arcPx

        canvasToScreenMatrix.postTranslate(dx, dy)

        val currentScale = currentScale().coerceAtLeast(1e-3f)
        var scaleFactor = span / prevSpan
        val targetScale = (currentScale * scaleFactor).coerceIn(MIN_ZOOM, MAX_ZOOM)
        scaleFactor = targetScale / currentScale
        canvasToScreenMatrix.postScale(scaleFactor, scaleFactor, midX, midY)

        var deltaDeg = rawDeltaDeg

        // Once a cardinal angle catches the canvas, ignore tiny twists so the snap feels magnetic.
        if (rotationSnapLatched && abs(deltaDeg) < ROTATION_SNAP_BREAK_DEG) {
            deltaDeg = 0f
        } else if (rotationSnapLatched) {
            rotationSnapLatched = false
        }
        if (abs(deltaDeg) > 0.0001f) {
            canvasToScreenMatrix.postRotate(deltaDeg, midX, midY)
        }
        if (!rotationSnapLatched) {
            rotationSnapLatched = applyMagneticAngleSnap(midX, midY)
        }

        publishTransform()
        prevMidX = midX
        prevMidY = midY
        prevSpan = span
        prevAngle = angle
    }

    private fun publishTransform() {
        if (!canvasToScreenMatrix.invert(screenToCanvasMatrix)) {
            screenToCanvasMatrix.reset()
        }
        onTransformChanged(canvasToScreenMatrix, screenToCanvasMatrix)
    }

    private fun currentScale(): Float {
        canvasToScreenMatrix.getValues(matrixValues)
        val scaleX = matrixValues[Matrix.MSCALE_X]
        val skewY = matrixValues[Matrix.MSKEW_Y]
        return hypot(scaleX, skewY)
    }

    private fun currentRotationDeg(): Float {
        canvasToScreenMatrix.getValues(matrixValues)
        val scaleX = matrixValues[Matrix.MSCALE_X]
        val skewY = matrixValues[Matrix.MSKEW_Y]
        return Math.toDegrees(atan2(skewY.toDouble(), scaleX.toDouble())).toFloat()
    }

    private fun applyMagneticAngleSnap(pivotX: Float, pivotY: Float): Boolean {
        var norm = currentRotationDeg() % 360f
        if (norm < 0f) norm += 360f
        val cardinals = floatArrayOf(0f, 90f, 180f, 270f, 360f)
        var nearest = 0f
        var best = Float.MAX_VALUE
        for (cardinal in cardinals) {
            val delta = abs(norm - cardinal)
            if (delta < best) {
                best = delta
                nearest = cardinal
            }
        }
        if (best > ROTATION_SNAP_THRESHOLD_DEG) {
            return false
        }
        if (best > 0.05f) {
            val correction = if (nearest >= 360f) -norm else nearest - norm
            canvasToScreenMatrix.postRotate(correction, pivotX, pivotY)
        }
        return true
    }

    companion object {
        private const val TAP_MAX_DURATION_MS = 250L
        private const val MIN_ZOOM = 0.10f
        private const val MAX_ZOOM = 64.0f
        private const val ROTATION_SNAP_THRESHOLD_DEG = 2.5f
        private const val ROTATION_SNAP_BREAK_DEG = 6.0f
        private const val QUICK_PINCH_RATIO = 0.45f
        private const val QUICK_PINCH_MAX_MS = 300L
    }
}
