package com.artistso.kravation.input

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Rect
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.view.Choreographer
import android.view.InputDevice
import android.view.MotionEvent
import android.view.SurfaceView
import android.view.ViewConfiguration
import androidx.graphics.lowlatency.BufferInfo
import androidx.graphics.lowlatency.GLFrontBufferedRenderer
import androidx.graphics.opengl.egl.EGLManager
import androidx.input.motionprediction.MotionEventPredictor
import com.artistso.kravation.bridge.LayerSnapshot
import com.artistso.kravation.bridge.NativeRendererBridge
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import kotlin.math.hypot

/**
 * Pre-allocated zero-GC ring-buffer slot transporting batched stylus samples
 * from the UI input thread to GLFrontBufferedRenderer's GL thread without heap allocation.
 */
class StrokeBatchSlot(maxPointsPerBatch: Int = 256) {
    val packedFloats = FloatArray(maxPointsPerBatch * NativeRendererBridge.FLOATS_PER_POINT)

    @Volatile
    var pointCount: Int = 0

    @Volatile
    var isStrokeStart: Boolean = false

    @Volatile
    var isQuickShapeSnap: Boolean = false

    fun reset(strokeStart: Boolean, quickShapeSnap: Boolean = false) {
        pointCount = 0
        isStrokeStart = strokeStart
        isQuickShapeSnap = quickShapeSnap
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
    private val mainHandler = Handler(Looper.getMainLooper())
    private val tmpPts = FloatArray(2)
    private val canvasToScreenValues = FloatArray(9)
    private val screenToCanvasValues = FloatArray(9)
    private val tileRange = IntArray(4)

    private val slotRing = Array(RING_SLOT_COUNT) { StrokeBatchSlot() }
    private var nextSlotIndex = 0
    private val emptyBatchList: List<StrokeBatchSlot> = emptyList()

    @Volatile
    var stylusOnlyMode: Boolean = false

    @Volatile
    var eyedropperArmed: Boolean = false

    @Volatile
    var quickShapeEnabled: Boolean = true

    @Volatile
    var liquifyActive: Boolean = false

    @Volatile
    var liquifyMode: Int = 0

    @Volatile
    var liquifyRadiusPx: Float = 120f

    @Volatile
    var liquifyStrength: Float = 0.65f

    @Volatile
    var liquifyDistortion: Float = 0.0f

    var onColorSampled: ((argb: Int) -> Unit)? = null
    var onQuickShapeSnapped: ((shapeType: Int) -> Unit)? = null

    var documentCanvasWidth: Int = 0
        private set
    var documentCanvasHeight: Int = 0
        private set

    private var stylusHovering = false
    private var activePointerId: Int = MotionEvent.INVALID_POINTER_ID
    private var activeStrokeIsStylus: Boolean = false
    private var isDrawingStroke: Boolean = false

    // Phase 5: QuickShape dwell timer (zero-GC pre-allocated runnable).
    private val dwellMoveThresholdPx = 2.5f * resources.displayMetrics.density
    private val dwellMinStrokePx = 16f * resources.displayMetrics.density
    private var dwellAnchorX = 0f
    private var dwellAnchorY = 0f
    private var strokeTravelPx = 0f
    private var lastRawScreenX = 0f
    private var lastRawScreenY = 0f
    private var dwellArmed = false
    private var quickShapeSnappedThisStroke = false
    private val dwellRunnable = Runnable {
        if (isDrawingStroke && quickShapeEnabled && !quickShapeSnappedThisStroke &&
            !liquifyActive && strokeTravelPx >= dwellMinStrokePx
        ) {
            val renderer = frontBufferedRenderer ?: return@Runnable
            quickShapeSnappedThisStroke = true
            dwellArmed = false
            val slot = acquireSlot(strokeStart = false, quickShapeSnap = true)
            renderer.renderFrontBufferedLayer(slot)
        }
    }

    // Phase 5: Liquify active drag state.
    private var isLiquifyDragging = false
    private var liquifyPointerId = MotionEvent.INVALID_POINTER_ID
    private var lastLiquifyCanvasX = 0f
    private var lastLiquifyCanvasY = 0f

    private var fingerCandidate = false
    private var pendingScreenX = 0f
    private var pendingScreenY = 0f
    private var pendingPressure = 0f
    private var pendingTilt = 0f
    private var pendingOrientation = 0f
    private val fingerSlopPx = ViewConfiguration.get(context).scaledTouchSlop.toFloat().coerceAtLeast(12f)

    private val isStylusActive: Boolean
        get() = stylusHovering || (isDrawingStroke && activeStrokeIsStylus)

    var onViewportChanged: ((zoom: Float, rotationDeg: Float, minTx: Int, minTy: Int, maxTx: Int, maxTy: Int) -> Unit)? = null
    var onHistoryChanged: ((undoCount: Int, redoCount: Int) -> Unit)? = null
    var onLayersChanged: ((List<LayerSnapshot>) -> Unit)? = null

    private var lastUndoCount = -1
    private var lastRedoCount = -1
    private var lastLayerGeneration = -1
    private val layerScratch = IntArray(NativeRendererBridge.MAX_LAYERS * NativeRendererBridge.LAYER_STRIDE)
    private var viewportRedrawPosted = false

    private val historyHook = StrokeHistoryHook(
        onUndo = { requestUndo() },
        onRedo = { requestRedo() },
    )

    private val gestureController = ViewportGestureController(
        onTransformChanged = { _, _ ->
            syncViewportToNative()
            requestViewportRedraw(immediate = false)
        },
        onUndoTriggered = { historyHook.undo() },
        onRedoTriggered = { historyHook.redo() },
        onFitToScreenTriggered = { performFitToScreen() },
        tapSlopPx = 28f * resources.displayMetrics.density,
    )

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
            if (param.isQuickShapeSnap) {
                val snappedType = nativeBridge.triggerQuickShapeSnapOnGlThread(
                    logicalWidth = width,
                    logicalHeight = height,
                    targetFboId = bufferInfo.frameBufferId,
                    bufferWidth = bufferInfo.width,
                    bufferHeight = bufferInfo.height,
                    transform = transform,
                )
                if (snappedType > 0) {
                    mainHandler.post { onQuickShapeSnapped?.invoke(snappedType) }
                }
                return
            }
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
            publishHistoryFromGlThread()
            publishLayersFromGlThread()
        }
    }

    private var frontBufferedRenderer: GLFrontBufferedRenderer<StrokeBatchSlot>? =
        GLFrontBufferedRenderer(this, frontBufferCallback)

    init {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            requestUnbufferedDispatch(InputDevice.SOURCE_CLASS_POINTER)
        }
        isFocusable = true
        isFocusableInTouchMode = true
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        super.onSizeChanged(w, h, oldw, oldh)
        if (w > 0 && h > 0) {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                systemGestureExclusionRect.set(0, 0, w, h)
                systemGestureExclusionRects = exclusionRectList
            }
            val canvasW = if (documentCanvasWidth > 0) documentCanvasWidth.toFloat() else w.toFloat()
            val canvasH = if (documentCanvasHeight > 0) documentCanvasHeight.toFloat() else h.toFloat()
            gestureController.setTargetSizes(w.toFloat(), h.toFloat(), canvasW, canvasH)
            gestureController.fitToScreen()
        }
    }

    fun publishViewport() {
        onViewportChanged?.invoke(
            gestureController.zoomScale,
            gestureController.rotationDegrees,
            tileRange[0],
            tileRange[1],
            tileRange[2],
            tileRange[3],
        )
    }

    fun fitToScreen() {
        performFitToScreen()
    }

    fun setDocumentCanvasSize(widthPx: Int, heightPx: Int) {
        if (widthPx <= 0 || heightPx <= 0) return
        if (widthPx == documentCanvasWidth && heightPx == documentCanvasHeight) return
        documentCanvasWidth = widthPx
        documentCanvasHeight = heightPx
        if (width > 0 && height > 0) {
            gestureController.setTargetSizes(
                width.toFloat(),
                height.toFloat(),
                widthPx.toFloat(),
                heightPx.toFloat(),
            )
            gestureController.fitToScreen()
        }
    }

    fun setEraser(erasing: Boolean) {
        nativeBridge.setErasing(erasing)
    }

    private var retiringDocument = false
    private var changingFlipbook = false
    private var flipbookPlaying = false
    private var exportingFlipbookFrame = false
    private val flipbookPlaybackGate = FlipbookPlaybackGate()

    fun setFlipbookPlaying(playing: Boolean): Boolean {
        if (playing && (isDrawingStroke || isLiquifyDragging || fingerCandidate || retiringDocument || changingFlipbook)) return false
        flipbookPlaybackGate.setPlaying(playing)
        flipbookPlaying = playing
        return true
    }

    // Commands run on the renderer thread, serialized with stroke commits.
    fun changeFlipbookLayer(id: Int, onionSkin: Boolean = false, playback: Boolean = false, onComplete: (Boolean) -> Unit) {
        val renderer = frontBufferedRenderer
        if (renderer == null || retiringDocument || changingFlipbook || isDrawingStroke || isLiquifyDragging || fingerCandidate) {
            onComplete(false); return
        }
        val token = if (playback) flipbookPlaybackGate.token() else null
        if (playback && token == null) { onComplete(false); return }
        changingFlipbook = true
        renderer.execute {
            val ok = if (token != null) flipbookPlaybackGate.runIfCurrent(token) {
                nativeBridge.setFlipbookLayer(id, onionSkin)
            } else nativeBridge.setFlipbookLayer(id, onionSkin)
            if (ok) publishLayersFromGlThread()
            mainHandler.post { changingFlipbook = false; onComplete(ok) }
        }
        renderer.renderMultiBufferedLayer(emptyBatchList)
    }

    fun canExportFlipbookFrame(): Boolean =
        frontBufferedRenderer != null && !retiringDocument && !changingFlipbook && !flipbookPlaying &&
            !exportingFlipbookFrame && !isDrawingStroke && !isLiquifyDragging && !fingerCandidate

    fun beginFlipbookFrameExport(): Boolean {
        if (!canExportFlipbookFrame()) return false
        exportingFlipbookFrame = true
        return true
    }

    fun endFlipbookFrameExport() { exportingFlipbookFrame = false }

    fun addFlipbookLayer(onComplete: (Int) -> Unit) {
        val renderer = frontBufferedRenderer
        if (renderer == null || retiringDocument || changingFlipbook || isDrawingStroke || isLiquifyDragging || fingerCandidate || flipbookPlaying) {
            onComplete(0); return
        }
        changingFlipbook = true
        renderer.execute {
            val id = nativeBridge.addFlipbookLayer()
            publishLayersFromGlThread()
            mainHandler.post { changingFlipbook = false; onComplete(id) }
        }
        renderer.renderMultiBufferedLayer(emptyBatchList)
    }

    fun retireDocument(thumbnailWebp: ByteArray?, onComplete: (Boolean) -> Unit) {
        if (retiringDocument || changingFlipbook || isDrawingStroke || isLiquifyDragging || fingerCandidate) {
            onComplete(false)
            return
        }
        val renderer = frontBufferedRenderer
        if (renderer == null) {
            onComplete(nativeBridge.retireDocument(thumbnailWebp))
            return
        }
        retiringDocument = true
        renderer.execute {
            val success = nativeBridge.retireDocument(thumbnailWebp)
            mainHandler.post {
                retiringDocument = false
                onComplete(success)
            }
        }
    }

    fun requestUndo() {
        val renderer = frontBufferedRenderer ?: return
        if (isDrawingStroke) {
            cancelActiveStroke(renderer)
        }
        renderer.execute {
            nativeBridge.undoOnGlThread()
            publishHistoryFromGlThread()
            publishLayersFromGlThread()
        }
        renderer.renderMultiBufferedLayer(emptyBatchList)
    }

    fun requestRedo() {
        val renderer = frontBufferedRenderer ?: return
        if (isDrawingStroke) {
            cancelActiveStroke(renderer)
        }
        renderer.execute {
            nativeBridge.redoOnGlThread()
            publishHistoryFromGlThread()
            publishLayersFromGlThread()
        }
        renderer.renderMultiBufferedLayer(emptyBatchList)
    }

    private fun performFitToScreen() {
        gestureController.fitToScreen()
    }

    private fun syncViewportToNative() {
        gestureController.canvasToScreenMatrix.getValues(canvasToScreenValues)
        gestureController.screenToCanvasMatrix.getValues(screenToCanvasValues)
        nativeBridge.setViewport(
            canvasToScreen = canvasToScreenValues,
            screenToCanvas = screenToCanvasValues,
            viewWidth = width.toFloat().coerceAtLeast(1f),
            viewHeight = height.toFloat().coerceAtLeast(1f),
            canvasWidth = if (documentCanvasWidth > 0) documentCanvasWidth.toFloat() else width.toFloat().coerceAtLeast(1f),
            canvasHeight = if (documentCanvasHeight > 0) documentCanvasHeight.toFloat() else height.toFloat().coerceAtLeast(1f),
            tileOut = tileRange,
        )
        val zoom = gestureController.zoomScale
        val rotation = gestureController.rotationDegrees
        val minTx = tileRange[0]
        val minTy = tileRange[1]
        val maxTx = tileRange[2]
        val maxTy = tileRange[3]
        mainHandler.post {
            onViewportChanged?.invoke(zoom, rotation, minTx, minTy, maxTx, maxTy)
        }
    }

    private fun requestViewportRedraw(immediate: Boolean) {
        val renderer = frontBufferedRenderer ?: return
        if (immediate) {
            renderer.renderMultiBufferedLayer(emptyBatchList)
            return
        }
        if (viewportRedrawPosted) return
        viewportRedrawPosted = true
        Choreographer.getInstance().postFrameCallback {
            viewportRedrawPosted = false
            frontBufferedRenderer?.renderMultiBufferedLayer(emptyBatchList)
        }
    }

    private fun publishHistoryFromGlThread() {
        val packed = nativeBridge.packHistoryCounts()
        val undoCount = packed and 0xFFFF
        val redoCount = (packed ushr 16) and 0xFFFF
        if (undoCount == lastUndoCount && redoCount == lastRedoCount) return
        lastUndoCount = undoCount
        lastRedoCount = redoCount
        mainHandler.post {
            onHistoryChanged?.invoke(undoCount, redoCount)
        }
    }

    private fun publishLayersFromGlThread() {
        val generation = nativeBridge.layerGeneration()
        if (generation == lastLayerGeneration) return
        val count = nativeBridge.copyLayers(layerScratch)
        lastLayerGeneration = generation
        val layers = ArrayList<LayerSnapshot>(count)
        val stride = NativeRendererBridge.LAYER_STRIDE
        for (i in 0 until count) {
            val base = i * stride
            val flags = layerScratch[base + 1]
            layers.add(
                LayerSnapshot(
                    id = layerScratch[base],
                    visible = (flags and NativeRendererBridge.LAYER_VISIBLE) != 0,
                    alphaLock = (flags and NativeRendererBridge.LAYER_ALPHA_LOCK) != 0,
                    clippingMask = (flags and NativeRendererBridge.LAYER_CLIPPING) != 0,
                    selected = (flags and NativeRendererBridge.LAYER_SELECTED) != 0,
                    blendMode = layerScratch[base + 2],
                    opacity = Float.fromBits(layerScratch[base + 3]),
                    tileCount = layerScratch[base + 4],
                )
            )
        }
        val published = layers.toList()
        mainHandler.post { onLayersChanged?.invoke(published) }
    }

    fun glAddLayer() = nativeBridge.addLayer()
    fun glDeleteLayer(id: Int) = nativeBridge.deleteLayer(id)
    fun glSelectLayer(id: Int) = nativeBridge.selectLayer(id)
    fun glMoveLayer(id: Int, hudDelta: Int) = nativeBridge.moveLayer(id, hudDelta)
    fun glSetLayerVisible(id: Int, visible: Boolean) = nativeBridge.setLayerVisible(id, visible)
    fun glSetLayerAlphaLock(id: Int, locked: Boolean) = nativeBridge.setLayerAlphaLock(id, locked)
    fun glSetLayerClipping(id: Int, clipping: Boolean) = nativeBridge.setLayerClipping(id, clipping)
    fun glSetLayerOpacity(id: Int, opacity: Float) = nativeBridge.setLayerOpacity(id, opacity)
    fun glSetLayerBlendMode(id: Int, mode: Int) = nativeBridge.setLayerBlendMode(id, mode)
    fun glRenameLayer(id: Int, name: String) = nativeBridge.renameLayer(id, name)
    fun glDuplicateLayer(id: Int) = nativeBridge.duplicateLayer(id)

    fun editDocument(block: () -> Unit) {
        val renderer = frontBufferedRenderer ?: return
        renderer.execute {
            block()
            publishLayersFromGlThread()
            publishHistoryFromGlThread()
        }
        renderer.renderMultiBufferedLayer(emptyBatchList)
    }

    fun setQuickShape(enabled: Boolean) {
        quickShapeEnabled = enabled
        nativeBridge.setQuickShapeEnabled(enabled)
    }

    fun setGuideMode(mode: Int) {
        nativeBridge.setGuideMode(mode)
    }

    fun copyCanvasToScreenMatrix(out: FloatArray) {
        if (out.size >= 9) {
            gestureController.canvasToScreenMatrix.getValues(out)
        }
    }

    fun beginEffectSession() {
        val renderer = frontBufferedRenderer ?: return
        renderer.execute {
            nativeBridge.beginEffectSessionOnGlThread()
        }
    }

    fun updateFilterPreview(
        kind: Int,
        hueDeg: Float,
        saturation: Float,
        brightness: Float,
        blurRadiusPx: Float,
        halftoneCellPx: Float,
        aberrationPx: Float,
        useCurves: Boolean,
        c0: Float,
        c1: Float,
        c2: Float,
        c3: Float,
    ) {
        val renderer = frontBufferedRenderer ?: return
        renderer.execute {
            nativeBridge.updateFilterPreviewOnGlThread(
                kind, hueDeg, saturation, brightness, blurRadiusPx, halftoneCellPx, aberrationPx,
                useCurves, c0, c1, c2, c3
            )
        }
        requestViewportRedraw(immediate = false)
    }

    fun resetLiquifyPreview() {
        val renderer = frontBufferedRenderer ?: return
        renderer.execute {
            nativeBridge.resetLiquifyPreviewOnGlThread()
        }
        renderer.renderMultiBufferedLayer(emptyBatchList)
    }

    fun commitEffectSession(
        isLiquify: Boolean,
        kind: Int,
        hueDeg: Float,
        saturation: Float,
        brightness: Float,
        blurRadiusPx: Float,
        halftoneCellPx: Float,
        aberrationPx: Float,
        useCurves: Boolean,
        c0: Float,
        c1: Float,
        c2: Float,
        c3: Float,
    ) {
        val renderer = frontBufferedRenderer ?: return
        renderer.execute {
            nativeBridge.commitEffectSessionOnGlThread(
                isLiquify, kind, hueDeg, saturation, brightness, blurRadiusPx, halftoneCellPx,
                aberrationPx, useCurves, c0, c1, c2, c3
            )
            publishHistoryFromGlThread()
            publishLayersFromGlThread()
        }
        renderer.renderMultiBufferedLayer(emptyBatchList)
    }

    fun cancelEffectSession() {
        val renderer = frontBufferedRenderer ?: return
        renderer.execute {
            nativeBridge.cancelEffectSessionOnGlThread()
        }
        renderer.renderMultiBufferedLayer(emptyBatchList)
    }

    private fun cancelDwellTimer() {
        mainHandler.removeCallbacks(dwellRunnable)
        dwellArmed = false
    }

    private fun resetDwellState(screenX: Float, screenY: Float) {
        cancelDwellTimer()
        dwellAnchorX = screenX
        dwellAnchorY = screenY
        lastRawScreenX = screenX
        lastRawScreenY = screenY
        strokeTravelPx = 0f
        quickShapeSnappedThisStroke = false
    }

    private fun updateDwellOnMove(screenX: Float, screenY: Float) {
        if (!quickShapeEnabled || quickShapeSnappedThisStroke || liquifyActive) return
        strokeTravelPx += hypot(screenX - lastRawScreenX, screenY - lastRawScreenY)
        lastRawScreenX = screenX
        lastRawScreenY = screenY
        val drift = hypot(screenX - dwellAnchorX, screenY - dwellAnchorY)
        if (drift > dwellMoveThresholdPx) {
            dwellAnchorX = screenX
            dwellAnchorY = screenY
            mainHandler.removeCallbacks(dwellRunnable)
            if (strokeTravelPx >= dwellMinStrokePx) {
                dwellArmed = true
                mainHandler.postDelayed(dwellRunnable, 400L)
            }
        } else if (!dwellArmed && strokeTravelPx >= dwellMinStrokePx) {
            dwellArmed = true
            mainHandler.postDelayed(dwellRunnable, 400L)
        }
    }

    private fun dispatchLiquifyDrag(screenX: Float, screenY: Float, pressure: Float, isStylus: Boolean) {
        val (cx, cy) = toCanvas(screenX, screenY)
        val dx = cx - lastLiquifyCanvasX
        val dy = cy - lastLiquifyCanvasY
        lastLiquifyCanvasX = cx
        lastLiquifyCanvasY = cy
        val mode = liquifyMode
        val radius = liquifyRadiusPx
        val strength = (liquifyStrength * normalizePressure(pressure, isStylus)).coerceIn(0.05f, 1.0f)
        val distortion = liquifyDistortion
        val renderer = frontBufferedRenderer ?: return
        renderer.execute {
            nativeBridge.applyLiquifyStepOnGlThread(mode, cx, cy, dx, dy, radius, strength, distortion)
        }
        requestViewportRedraw(immediate = false)
    }

    private fun consumeSample(screenX: Float, screenY: Float): Boolean {
        if (!eyedropperArmed) return false
        tmpPts[0] = screenX
        tmpPts[1] = screenY
        gestureController.screenToCanvasMatrix.mapPoints(tmpPts)
        val argb = nativeBridge.sampleCanvas(tmpPts[0], tmpPts[1])
        eyedropperArmed = false
        mainHandler.post { onColorSampled?.invoke(argb) }
        return true
    }

    private fun acquireSlot(strokeStart: Boolean, quickShapeSnap: Boolean = false): StrokeBatchSlot {
        val slot = slotRing[nextSlotIndex and RING_MASK]
        nextSlotIndex++
        slot.reset(strokeStart, quickShapeSnap)
        return slot
    }

    private fun isStylusTool(toolType: Int): Boolean {
        return toolType == MotionEvent.TOOL_TYPE_STYLUS ||
            toolType == MotionEvent.TOOL_TYPE_ERASER
    }

    private fun toCanvas(x: Float, y: Float): Pair<Float, Float> {
        tmpPts[0] = x
        tmpPts[1] = y
        gestureController.screenToCanvasMatrix.mapPoints(tmpPts)
        return tmpPts[0] to tmpPts[1]
    }

    private fun appendSample(
        slot: StrokeBatchSlot,
        x: Float,
        y: Float,
        pressure: Float,
        tilt: Float,
        orientation: Float,
        predicted: Boolean,
        stylus: Boolean,
    ) {
        val (cx, cy) = toCanvas(x, y)
        slot.appendPoint(
            x = cx,
            y = cy,
            pressure = normalizePressure(pressure, stylus),
            tilt = tilt,
            orientation = orientation,
            isPredicted = predicted
        )
    }

    @SuppressLint("ClickableViewAccessibility")
    override fun onTouchEvent(event: MotionEvent): Boolean {
        if (retiringDocument || changingFlipbook || flipbookPlaying || exportingFlipbookFrame) return true
        val renderer = frontBufferedRenderer ?: return false
        val isHardwarePalmCanceled =
            event.actionMasked == MotionEvent.ACTION_CANCEL ||
                (event.flags and MotionEvent.FLAG_CANCELED) != 0

        if (isHardwarePalmCanceled) {
            cancelDwellTimer()
            isLiquifyDragging = false
            liquifyPointerId = MotionEvent.INVALID_POINTER_ID
            fingerCandidate = false
            stylusHovering = false
            gestureController.onFingerTouchEvent(event)
            if (isDrawingStroke) {
                cancelActiveStroke(renderer)
            }
            return true
        }

        // Phase 5: Liquify mode intercepts single-pointer drags while preserving multi-finger camera gestures.
        if (liquifyActive) {
            when (event.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    val toolType = event.getToolType(0)
                    val isStylus = isStylusTool(toolType)
                    if (isStylus || !stylusOnlyMode) {
                        liquifyPointerId = event.getPointerId(0)
                        isLiquifyDragging = true
                        val (cx, cy) = toCanvas(event.x, event.y)
                        lastLiquifyCanvasX = cx
                        lastLiquifyCanvasY = cy
                        if (liquifyMode != 0) {
                            dispatchLiquifyDrag(event.x, event.y, event.pressure, isStylus)
                        }
                    }
                    if (!isStylus) {
                        gestureController.onFingerTouchEvent(event)
                    }
                    return true
                }
                MotionEvent.ACTION_POINTER_DOWN -> {
                    isLiquifyDragging = false
                    liquifyPointerId = MotionEvent.INVALID_POINTER_ID
                    gestureController.onFingerTouchEvent(event)
                    return true
                }
                MotionEvent.ACTION_MOVE -> {
                    if (isLiquifyDragging && event.pointerCount == 1) {
                        val ptrIdx = event.findPointerIndex(liquifyPointerId)
                        if (ptrIdx >= 0) {
                            dispatchLiquifyDrag(
                                event.getX(ptrIdx),
                                event.getY(ptrIdx),
                                event.getPressure(ptrIdx),
                                isStylusTool(event.getToolType(ptrIdx)),
                            )
                        }
                        return true
                    }
                    gestureController.onFingerTouchEvent(event)
                    return true
                }
                MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP -> {
                    isLiquifyDragging = false
                    liquifyPointerId = MotionEvent.INVALID_POINTER_ID
                    gestureController.onFingerTouchEvent(event)
                    return true
                }
            }
            return true
        }

        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                if (Build.VERSION.SDK_INT < Build.VERSION_CODES.R) {
                    requestUnbufferedDispatch(event)
                }
                val toolType = event.getToolType(0)
                if (isStylusTool(toolType)) {
                    if (consumeSample(event.x, event.y)) return true
                    gestureController.cancelGesture()
                    fingerCandidate = false
                    stylusHovering = true
                    beginStylusStroke(event, 0, renderer)
                    return true
                }
                if (consumeSample(event.x, event.y)) return true
                if (isStylusActive) {
                    return true
                }
                gestureController.onFingerTouchEvent(event)
                if (!stylusOnlyMode) {
                    fingerCandidate = true
                    pendingScreenX = event.x
                    pendingScreenY = event.y
                    pendingPressure = event.pressure
                    pendingTilt = event.getAxisValue(MotionEvent.AXIS_TILT)
                    pendingOrientation = event.getAxisValue(MotionEvent.AXIS_ORIENTATION)
                }
                return true
            }

            MotionEvent.ACTION_POINTER_DOWN -> {
                val actionIdx = event.actionIndex
                val newToolType = event.getToolType(actionIdx)
                if (isStylusTool(newToolType)) {
                    gestureController.cancelGesture()
                    fingerCandidate = false
                    if (isDrawingStroke && !activeStrokeIsStylus) {
                        cancelActiveStroke(renderer)
                    }
                    stylusHovering = true
                    beginStylusStroke(event, actionIdx, renderer)
                    return true
                }
                if (isStylusActive) {
                    return true
                }
                if (fingerCandidate || (isDrawingStroke && !activeStrokeIsStylus)) {
                    val wasDrawing = isDrawingStroke
                    fingerCandidate = false
                    if (wasDrawing) {
                        cancelActiveStroke(renderer)
                        gestureController.disarmTap()
                    }
                }
                gestureController.onFingerTouchEvent(event)
                return true
            }

            MotionEvent.ACTION_MOVE -> {
                if (isDrawingStroke) {
                    val ptrIdx = event.findPointerIndex(activePointerId)
                    if (ptrIdx < 0) return true
                    updateDwellOnMove(event.getX(ptrIdx), event.getY(ptrIdx))
                    predictor.record(event)
                    val slot = acquireSlot(strokeStart = false)
                    val histCount = event.historySize
                    for (h in 0 until histCount) {
                        appendSample(
                            slot,
                            event.getHistoricalX(ptrIdx, h),
                            event.getHistoricalY(ptrIdx, h),
                            event.getHistoricalPressure(ptrIdx, h),
                            event.getHistoricalAxisValue(MotionEvent.AXIS_TILT, ptrIdx, h),
                            event.getHistoricalAxisValue(MotionEvent.AXIS_ORIENTATION, ptrIdx, h),
                            predicted = false,
                            stylus = activeStrokeIsStylus,
                        )
                    }
                    appendSample(
                        slot,
                        event.getX(ptrIdx),
                        event.getY(ptrIdx),
                        event.getPressure(ptrIdx),
                        event.getAxisValue(MotionEvent.AXIS_TILT, ptrIdx),
                        event.getAxisValue(MotionEvent.AXIS_ORIENTATION, ptrIdx),
                        predicted = false,
                        stylus = activeStrokeIsStylus,
                    )
                    val predictedEvent = predictor.predict()
                    if (predictedEvent != null) {
                        val predIdx = predictedEvent.findPointerIndex(activePointerId)
                        if (predIdx >= 0) {
                            appendSample(
                                slot,
                                predictedEvent.getX(predIdx),
                                predictedEvent.getY(predIdx),
                                predictedEvent.getPressure(predIdx),
                                predictedEvent.getAxisValue(MotionEvent.AXIS_TILT, predIdx),
                                predictedEvent.getAxisValue(MotionEvent.AXIS_ORIENTATION, predIdx),
                                predicted = true,
                                stylus = activeStrokeIsStylus,
                            )
                        }
                        predictedEvent.recycle()
                    }
                    renderer.renderFrontBufferedLayer(slot)
                    return true
                }

                if (isStylusActive) {
                    return true
                }
                gestureController.onFingerTouchEvent(event)
                if (fingerCandidate && event.pointerCount == 1) {
                    val dx = event.x - pendingScreenX
                    val dy = event.y - pendingScreenY
                    if (hypot(dx, dy) >= fingerSlopPx) {
                        beginFingerStrokeFromPending(event, renderer)
                    }
                }
                return true
            }

            MotionEvent.ACTION_POINTER_UP -> {
                if (isStylusActive && !isDrawingStroke) {
                    return true
                }
                if (!isDrawingStroke) {
                    gestureController.onFingerTouchEvent(event)
                    return true
                }
                val liftedId = event.getPointerId(event.actionIndex)
                if (liftedId == activePointerId) {
                    finishActiveStroke(event, event.actionIndex, renderer)
                }
                return true
            }

            MotionEvent.ACTION_UP -> {
                if (isStylusTool(event.getToolType(0))) {
                    stylusHovering = false
                }
                if (isDrawingStroke) {
                    val ptrIdx = event.findPointerIndex(activePointerId).coerceAtLeast(0)
                    finishActiveStroke(event, ptrIdx, renderer)
                    return true
                }
                if (!isStylusActive) {
                    gestureController.onFingerTouchEvent(event)
                }
                if (fingerCandidate) {
                    emitFingerTap(renderer)
                }
                fingerCandidate = false
                return true
            }
        }
        return true
    }

    override fun onHoverEvent(event: MotionEvent): Boolean {
        if (!isStylusTool(event.getToolType(0))) {
            return super.onHoverEvent(event)
        }
        val hovering = event.actionMasked != MotionEvent.ACTION_HOVER_EXIT
        if (hovering && !stylusHovering) {
            gestureController.cancelGesture()
            fingerCandidate = false
        }
        if (!isDrawingStroke) {
            stylusHovering = hovering
        } else if (!hovering) {
            stylusHovering = false
        }
        return true
    }

    private fun beginStylusStroke(
        event: MotionEvent,
        index: Int,
        renderer: GLFrontBufferedRenderer<StrokeBatchSlot>
    ) {
        activePointerId = event.getPointerId(index)
        activeStrokeIsStylus = true
        isDrawingStroke = true
        fingerCandidate = false
        resetDwellState(event.getX(index), event.getY(index))
        predictor.record(event)
        val slot = acquireSlot(strokeStart = true)
        appendSample(
            slot,
            event.getX(index),
            event.getY(index),
            event.getPressure(index),
            event.getAxisValue(MotionEvent.AXIS_TILT, index),
            event.getAxisValue(MotionEvent.AXIS_ORIENTATION, index),
            predicted = false,
            stylus = true,
        )
        renderer.renderFrontBufferedLayer(slot)
    }

    private fun beginFingerStrokeFromPending(
        event: MotionEvent,
        renderer: GLFrontBufferedRenderer<StrokeBatchSlot>
    ) {
        val ptrIdx = 0
        activePointerId = event.getPointerId(ptrIdx)
        activeStrokeIsStylus = false
        isDrawingStroke = true
        fingerCandidate = false
        resetDwellState(pendingScreenX, pendingScreenY)
        updateDwellOnMove(event.getX(ptrIdx), event.getY(ptrIdx))
        predictor.record(event)
        val slot = acquireSlot(strokeStart = true)
        appendSample(
            slot,
            pendingScreenX,
            pendingScreenY,
            pendingPressure,
            pendingTilt,
            pendingOrientation,
            predicted = false,
            stylus = false,
        )
        val histCount = event.historySize
        for (h in 0 until histCount) {
            appendSample(
                slot,
                event.getHistoricalX(ptrIdx, h),
                event.getHistoricalY(ptrIdx, h),
                event.getHistoricalPressure(ptrIdx, h),
                event.getHistoricalAxisValue(MotionEvent.AXIS_TILT, ptrIdx, h),
                event.getHistoricalAxisValue(MotionEvent.AXIS_ORIENTATION, ptrIdx, h),
                predicted = false,
                stylus = false,
            )
        }
        appendSample(
            slot,
            event.getX(ptrIdx),
            event.getY(ptrIdx),
            event.getPressure(ptrIdx),
            event.getAxisValue(MotionEvent.AXIS_TILT, ptrIdx),
            event.getAxisValue(MotionEvent.AXIS_ORIENTATION, ptrIdx),
            predicted = false,
            stylus = false,
        )
        renderer.renderFrontBufferedLayer(slot)
    }

    private fun emitFingerTap(renderer: GLFrontBufferedRenderer<StrokeBatchSlot>) {
        fingerCandidate = false
        activeStrokeIsStylus = false
        isDrawingStroke = true
        activePointerId = 0
        val slot = acquireSlot(strokeStart = true)
        appendSample(
            slot,
            pendingScreenX,
            pendingScreenY,
            pendingPressure,
            pendingTilt,
            pendingOrientation,
            predicted = false,
            stylus = false,
        )
        renderer.renderFrontBufferedLayer(slot)
        renderer.commit()
        isDrawingStroke = false
        activePointerId = MotionEvent.INVALID_POINTER_ID
    }

    private fun normalizePressure(rawPressure: Float, isStylus: Boolean): Float {
        return if (isStylus) {
            if (rawPressure > 0.001f) rawPressure.coerceIn(0.02f, 1.0f) else 0.55f
        } else {
            if (rawPressure in 0.05f..0.95f) rawPressure else 0.65f
        }
    }

    private fun finishActiveStroke(
        event: MotionEvent,
        ptrIdx: Int,
        renderer: GLFrontBufferedRenderer<StrokeBatchSlot>
    ) {
        cancelDwellTimer()
        if (!quickShapeSnappedThisStroke) {
            val slot = acquireSlot(strokeStart = false)
            val safeIdx = ptrIdx.coerceIn(0, event.pointerCount - 1)
            appendSample(
                slot,
                event.getX(safeIdx),
                event.getY(safeIdx),
                event.getPressure(safeIdx),
                event.getAxisValue(MotionEvent.AXIS_TILT, safeIdx),
                event.getAxisValue(MotionEvent.AXIS_ORIENTATION, safeIdx),
                predicted = false,
                stylus = activeStrokeIsStylus,
            )
            renderer.renderFrontBufferedLayer(slot)
        }
        renderer.commit()

        isDrawingStroke = false
        quickShapeSnappedThisStroke = false
        activePointerId = MotionEvent.INVALID_POINTER_ID
        activeStrokeIsStylus = false
        if (event.actionMasked == MotionEvent.ACTION_UP &&
            !isStylusTool(event.getToolType(0))
        ) {
            stylusHovering = false
        }
    }

    private fun cancelActiveStroke(renderer: GLFrontBufferedRenderer<StrokeBatchSlot>) {
        cancelDwellTimer()
        isDrawingStroke = false
        quickShapeSnappedThisStroke = false
        activePointerId = MotionEvent.INVALID_POINTER_ID
        activeStrokeIsStylus = false
        fingerCandidate = false
        renderer.cancel()
        renderer.execute {
            nativeBridge.cancelStrokeOnGlThread()
        }
    }

    fun clearCanvas() {
        val renderer = frontBufferedRenderer ?: return
        cancelDwellTimer()
        isDrawingStroke = false
        quickShapeSnappedThisStroke = false
        activePointerId = MotionEvent.INVALID_POINTER_ID
        fingerCandidate = false
        renderer.cancel()
        renderer.execute {
            nativeBridge.clearCanvasOnGlThread()
            publishHistoryFromGlThread()
            publishLayersFromGlThread()
        }
        renderer.clear()
        renderer.renderMultiBufferedLayer(emptyBatchList)
    }

    fun release() {
        cancelDwellTimer()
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
