package com.artistso.kravation.bridge

import android.app.ActivityManager
import android.content.Context
import android.content.res.AssetManager
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.FloatBuffer
import kotlin.math.pow

data class LayerSnapshot(
    val id: Int,
    val visible: Boolean,
    val alphaLock: Boolean,
    val clippingMask: Boolean,
    val selected: Boolean,
    val blendMode: Int,
    val opacity: Float,
    val tileCount: Int,
)

class NativeRendererBridge(assetManager: AssetManager) {
    companion object {
        init {
            System.loadLibrary("artengine_native")
        }

        // Stride: [x, y, pressure, tilt, orientation, isPredicted]
        const val FLOATS_PER_POINT = 6
        const val MAX_BATCH_POINTS = 1024
        const val MAX_LAYERS = 24
        const val LAYER_STRIDE = 5

        const val LAYER_VISIBLE = 1
        const val LAYER_ALPHA_LOCK = 2
        const val LAYER_CLIPPING = 4
        const val LAYER_SELECTED = 8

        val BLEND_MODE_NAMES = listOf(
            "Normal",
            "Multiply",
            "Screen",
            "Overlay",
            "Color Dodge",
            "Color Burn",
            "Linear Burn",
            "Add",
            "Soft Light",
        )

        fun availMemBytes(context: Context): Long {
            val info = ActivityManager.MemoryInfo()
            val activityManager = context.getSystemService(ActivityManager::class.java)
            activityManager.getMemoryInfo(info)
            return info.availMem
        }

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

    fun setAvailMem(availMem: Long) {
        val h = nativeHandle
        if (h != 0L && availMem > 0L) {
            nativeSetAvailMem(h, availMem)
        }
    }

    fun layerGeneration(): Int {
        val h = nativeHandle
        return if (h != 0L) nativeLayerGeneration(h) else 0
    }

    fun copyLayers(out: IntArray): Int {
        val h = nativeHandle
        if (h == 0L || out.size < LAYER_STRIDE) return 0
        return nativeCopyLayers(h, out)
    }

    fun addLayer(): Int {
        val h = nativeHandle
        return if (h != 0L) nativeAddLayer(h) else 0
    }

    fun deleteLayer(id: Int): Boolean {
        val h = nativeHandle
        return h != 0L && nativeDeleteLayer(h, id)
    }

    fun selectLayer(id: Int) {
        val h = nativeHandle
        if (h != 0L) nativeSelectLayer(h, id)
    }

    fun moveLayer(id: Int, hudDelta: Int) {
        val h = nativeHandle
        if (h != 0L) nativeMoveLayer(h, id, hudDelta)
    }

    fun setLayerVisible(id: Int, visible: Boolean) {
        val h = nativeHandle
        if (h != 0L) nativeSetLayerVisible(h, id, visible)
    }

    fun setLayerAlphaLock(id: Int, locked: Boolean) {
        val h = nativeHandle
        if (h != 0L) nativeSetLayerAlphaLock(h, id, locked)
    }

    fun setLayerClipping(id: Int, clipping: Boolean) {
        val h = nativeHandle
        if (h != 0L) nativeSetLayerClipping(h, id, clipping)
    }

    fun setLayerOpacity(id: Int, opacity: Float) {
        val h = nativeHandle
        if (h != 0L) nativeSetLayerOpacity(h, id, opacity)
    }

    fun setLayerBlendMode(id: Int, mode: Int) {
        val h = nativeHandle
        if (h != 0L) nativeSetLayerBlendMode(h, id, mode)
    }

    fun bindProject(directory: String): Boolean {
        val h = nativeHandle
        return h != 0L && nativeBindProject(h, directory)
    }

    fun flushPendingSaves(thumbnailWebp: ByteArray?): Boolean {
        val h = nativeHandle
        return h != 0L && nativeFlushPendingSaves(h, thumbnailWebp)
    }

    fun retireDocument(thumbnailWebp: ByteArray?) {
        val h = nativeHandle
        if (h != 0L) nativeRetireDocument(h, thumbnailWebp)
    }

    fun manifestJson(): String {
        val h = nativeHandle
        return if (h != 0L) nativeManifestJson(h) else ""
    }

    fun exportArtdoc(destPath: String): Boolean {
        val h = nativeHandle
        return h != 0L && nativeExportArtdoc(h, destPath)
    }

    fun exportPng(destPath: String): Boolean {
        val h = nativeHandle
        return h != 0L && nativeExportPng(h, destPath)
    }

    fun exportDirectory(directory: String, destPath: String): Boolean {
        val h = nativeHandle
        return h != 0L && nativeExportDirectory(h, directory, destPath)
    }

    fun importArtdoc(zipPath: String, destDirectory: String): Boolean {
        val h = nativeHandle
        return h != 0L && nativeImportArtdoc(h, zipPath, destDirectory)
    }

    fun beginImageImport(
        directory: String,
        width: Int,
        height: Int,
        dpi: Float,
        colorProfile: String,
        title: String,
        backgroundColor: String,
        maxLayers: Int,
    ): Boolean {
        val h = nativeHandle
        return h != 0L && nativeBeginImageImport(
            h, directory, width, height, dpi, colorProfile, title, backgroundColor, maxLayers
        )
    }

    fun importImageTile(tx: Int, ty: Int, width: Int, height: Int, rgba: ByteArray): Boolean {
        val h = nativeHandle
        return h != 0L && nativeImportImageTile(h, tx, ty, width, height, rgba)
    }

    fun finishImageImport() {
        val h = nativeHandle
        if (h != 0L) nativeFinishImageImport(h)
    }

    fun renderPreview(edge: Int): IntArray? {
        val h = nativeHandle
        if (h == 0L) return null
        return nativeRenderPreview(h, edge)
    }

    fun sampleCanvas(x: Float, y: Float): Int {
        val h = nativeHandle
        return if (h != 0L) nativeSampleColor(h, x, y) else 0
    }

    fun setErasing(erasing: Boolean) {
        val h = nativeHandle
        if (h != 0L) nativeSetErasing(h, erasing)
    }

    fun setDocumentTitle(title: String): Boolean {
        val h = nativeHandle
        return h != 0L && nativeSetTitle(h, title)
    }

    fun renameLayer(id: Int, name: String): Boolean {
        val h = nativeHandle
        return h != 0L && nativeRenameLayer(h, id, name)
    }

    fun duplicateLayer(id: Int): Int {
        val h = nativeHandle
        return if (h != 0L) nativeDuplicateLayer(h, id) else 0
    }

    fun setAntPhase(phase: Float) {
        val h = nativeHandle
        if (h != 0L) nativeSetAntPhase(h, phase)
    }

    fun setGuide(mode: Int, assisted: Boolean) {
        val h = nativeHandle
        if (h != 0L) nativeSetGuide(h, mode, assisted)
    }

    fun clearSelection() {
        val h = nativeHandle
        if (h != 0L) nativeClearSelection(h)
    }

    fun invertSelection() {
        val h = nativeHandle
        if (h != 0L) nativeInvertSelection(h)
    }

    fun selectPolygon(points: FloatArray, op: Int) {
        val h = nativeHandle
        if (h != 0L && points.size >= 6) nativeSelectPolygon(h, points, op)
    }

    fun selectRect(x0: Float, y0: Float, x1: Float, y1: Float, op: Int) {
        val h = nativeHandle
        if (h != 0L) nativeSelectRect(h, x0, y0, x1, y1, op)
    }

    fun beginFill(x: Float, y: Float, r: Float, g: Float, b: Float, a: Float, threshold: Float): Boolean {
        val h = nativeHandle
        return h != 0L && nativeBeginFill(h, x, y, r, g, b, a, threshold)
    }

    fun previewFill(threshold: Float): Boolean {
        val h = nativeHandle
        return h != 0L && nativePreviewFill(h, threshold)
    }

    fun commitFill(): Boolean {
        val h = nativeHandle
        return h != 0L && nativeCommitFill(h)
    }

    fun cancelFill() {
        val h = nativeHandle
        if (h != 0L) nativeCancelFill(h)
    }

    fun beginLiquify(): Boolean {
        val h = nativeHandle
        return h != 0L && nativeBeginLiquify(h)
    }

    fun dragLiquify(mode: Int, x: Float, y: Float, dx: Float, dy: Float, radius: Float, strength: Float): Boolean {
        val h = nativeHandle
        return h != 0L && nativeDragLiquify(h, mode, x, y, dx, dy, radius, strength)
    }

    fun applyLiquify(): Boolean {
        val h = nativeHandle
        return h != 0L && nativeApplyLiquify(h)
    }

    fun resetLiquify() {
        val h = nativeHandle
        if (h != 0L) nativeResetLiquify(h)
    }

    fun cancelLiquify() {
        val h = nativeHandle
        if (h != 0L) nativeCancelLiquify(h)
    }

    fun beginFilter(): Boolean {
        val h = nativeHandle
        return h != 0L && nativeBeginFilter(h)
    }

    fun previewFilter(
        kind: Int,
        hue: Float,
        saturation: Float,
        brightness: Float,
        shadows: Float,
        mids: Float,
        highs: Float,
        blur: Float,
        halftone: Float,
        chroma: Float,
    ): Boolean {
        val h = nativeHandle
        return h != 0L && nativePreviewFilter(h, kind, hue, saturation, brightness, shadows, mids, highs, blur, halftone, chroma)
    }

    fun applyFilter(): Boolean {
        val h = nativeHandle
        return h != 0L && nativeApplyFilter(h)
    }

    fun cancelFilter() {
        val h = nativeHandle
        if (h != 0L) nativeCancelFilter(h)
    }

    fun lockQuickShape(points: FloatArray): Boolean {
        val h = nativeHandle
        return h != 0L && nativeLockQuickShape(h, points)
    }

    fun dragQuickShape(x: Float, y: Float) {
        val h = nativeHandle
        if (h != 0L) nativeDragQuickShape(h, x, y)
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
    private external fun nativeSetAvailMem(handle: Long, availMem: Long)
    private external fun nativeLayerGeneration(handle: Long): Int
    private external fun nativeCopyLayers(handle: Long, out: IntArray): Int
    private external fun nativeAddLayer(handle: Long): Int
    private external fun nativeDeleteLayer(handle: Long, layerId: Int): Boolean
    private external fun nativeSelectLayer(handle: Long, layerId: Int): Boolean
    private external fun nativeMoveLayer(handle: Long, layerId: Int, hudDelta: Int): Boolean
    private external fun nativeSetLayerVisible(handle: Long, layerId: Int, visible: Boolean)
    private external fun nativeSetLayerAlphaLock(handle: Long, layerId: Int, locked: Boolean)
    private external fun nativeSetLayerClipping(handle: Long, layerId: Int, clipping: Boolean)
    private external fun nativeSetLayerOpacity(handle: Long, layerId: Int, opacity: Float)
    private external fun nativeSetLayerBlendMode(handle: Long, layerId: Int, mode: Int)
    private external fun nativeBindProject(handle: Long, directory: String): Boolean
    private external fun nativeFlushPendingSaves(handle: Long, thumbnailWebp: ByteArray?): Boolean
    private external fun nativeRetireDocument(handle: Long, thumbnailWebp: ByteArray?)
    private external fun nativeManifestJson(handle: Long): String
    private external fun nativeExportArtdoc(handle: Long, destPath: String): Boolean
    private external fun nativeExportPng(handle: Long, destPath: String): Boolean
    private external fun nativeExportDirectory(handle: Long, directory: String, destPath: String): Boolean
    private external fun nativeImportArtdoc(handle: Long, zipPath: String, destDirectory: String): Boolean
    private external fun nativeBeginImageImport(
        handle: Long,
        directory: String,
        width: Int,
        height: Int,
        dpi: Float,
        colorProfile: String,
        title: String,
        backgroundColor: String,
        maxLayers: Int,
    ): Boolean
    private external fun nativeImportImageTile(
        handle: Long,
        tx: Int,
        ty: Int,
        width: Int,
        height: Int,
        rgba: ByteArray,
    ): Boolean
    private external fun nativeFinishImageImport(handle: Long)
    private external fun nativeRenderPreview(handle: Long, edge: Int): IntArray?
    private external fun nativeSampleColor(handle: Long, x: Float, y: Float): Int
    private external fun nativeSetErasing(handle: Long, erasing: Boolean)
    private external fun nativeSetTitle(handle: Long, title: String): Boolean
    private external fun nativeRenameLayer(handle: Long, layerId: Int, name: String): Boolean
    private external fun nativeDuplicateLayer(handle: Long, layerId: Int): Int
    private external fun nativeSetAntPhase(handle: Long, phase: Float)
    private external fun nativeSetGuide(handle: Long, mode: Int, assisted: Boolean)
    private external fun nativeSelectionSegmentCount(handle: Long): Int
    private external fun nativeClearSelection(handle: Long)
    private external fun nativeInvertSelection(handle: Long)
    private external fun nativeSelectPolygon(handle: Long, points: FloatArray, op: Int)
    private external fun nativeSelectRect(handle: Long, x0: Float, y0: Float, x1: Float, y1: Float, op: Int)
    private external fun nativeBeginFill(handle: Long, x: Float, y: Float, r: Float, g: Float, b: Float, a: Float, threshold: Float): Boolean
    private external fun nativePreviewFill(handle: Long, threshold: Float): Boolean
    private external fun nativeCommitFill(handle: Long): Boolean
    private external fun nativeCancelFill(handle: Long)
    private external fun nativeBeginLiquify(handle: Long): Boolean
    private external fun nativeDragLiquify(handle: Long, mode: Int, x: Float, y: Float, dx: Float, dy: Float, radius: Float, strength: Float): Boolean
    private external fun nativeApplyLiquify(handle: Long): Boolean
    private external fun nativeResetLiquify(handle: Long)
    private external fun nativeCancelLiquify(handle: Long)
    private external fun nativeBeginFilter(handle: Long): Boolean
    private external fun nativePreviewFilter(
        handle: Long,
        kind: Int,
        hue: Float,
        saturation: Float,
        brightness: Float,
        shadows: Float,
        mids: Float,
        highs: Float,
        blur: Float,
        halftone: Float,
        chroma: Float,
    ): Boolean
    private external fun nativeApplyFilter(handle: Long): Boolean
    private external fun nativeCancelFilter(handle: Long)
    private external fun nativeLockQuickShape(handle: Long, points: FloatArray): Boolean
    private external fun nativeDragQuickShape(handle: Long, x: Float, y: Float)
}
