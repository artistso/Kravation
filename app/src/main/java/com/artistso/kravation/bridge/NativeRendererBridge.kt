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

    // Export runs off the main thread; keep destruction from freeing its native
    // context between reading the handle and returning from JNI.
    private val frameExportLifetimeLock = Any()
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

    fun setFlipbookLayer(id: Int, onionSkin: Boolean): Boolean {
        val h = nativeHandle
        return h != 0L && nativeSetFlipbookLayer(h, id, onionSkin)
    }

    fun addFlipbookLayer(): Int {
        val h = nativeHandle
        return if (h != 0L) nativeAddFlipbookLayer(h) else 0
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

    fun retireDocument(thumbnailWebp: ByteArray?): Boolean {
        val h = nativeHandle
        return h != 0L && nativeRetireDocument(h, thumbnailWebp)
    }

    fun manifestJson(): String {
        val h = nativeHandle
        return if (h != 0L) nativeManifestJson(h) else ""
    }

    fun exportArtdoc(destPath: String): Boolean {
        val h = nativeHandle
        return h != 0L && nativeExportArtdoc(h, destPath)
    }

    fun exportFlipbookFramePng(layerId: Int, directory: String, destPath: String): Boolean =
        synchronized(frameExportLifetimeLock) {
            val h = nativeHandle
            h != 0L && nativeExportFlipbookFramePng(h, layerId, directory, destPath)
        }

    fun prepareFlipbookSequence(directory: String, ids: IntArray): Long = synchronized(frameExportLifetimeLock) {
        val h = nativeHandle
        if (h != 0L) nativePrepareFlipbookSequence(h, directory, ids) else -1L
    }

    fun exportFlipbookSequenceFrame(directory: String, ids: IntArray, generation: Long, id: Int, dest: String): Boolean =
        synchronized(frameExportLifetimeLock) {
            val h = nativeHandle
            h != 0L && nativeExportFlipbookSequenceFrame(h, directory, ids, generation, id, dest)
        }

    fun checkFlipbookSequence(directory: String, ids: IntArray, generation: Long): Boolean = synchronized(frameExportLifetimeLock) {
        val h = nativeHandle
        h != 0L && nativeCheckFlipbookSequence(h, directory, ids, generation)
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

    fun releaseEngine() {
        synchronized(frameExportLifetimeLock) {
            val h = nativeHandle
            if (h != 0L) {
                nativeHandle = 0L
                nativeDestroyEngine(h)
            }
        }
    }

    fun setQuickShapeEnabled(enabled: Boolean) {
        val h = nativeHandle
        if (h != 0L) nativeSetQuickShapeEnabled(h, enabled)
    }

    fun triggerQuickShapeSnapOnGlThread(
        logicalWidth: Int,
        logicalHeight: Int,
        targetFboId: Int,
        bufferWidth: Int,
        bufferHeight: Int,
        transform: FloatArray,
    ): Int {
        val h = nativeHandle
        if (h == 0L) return 0
        return nativeTriggerQuickShapeSnap(
            h,
            logicalWidth,
            logicalHeight,
            targetFboId,
            bufferWidth,
            bufferHeight,
            transform,
        )
    }

    fun setGuideMode(mode: Int) {
        val h = nativeHandle
        if (h != 0L) nativeSetGuideMode(h, mode)
    }

    fun beginEffectSessionOnGlThread(): Boolean {
        val h = nativeHandle
        return h != 0L && nativeBeginEffectSession(h)
    }

    fun updateFilterPreviewOnGlThread(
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
    ): Boolean {
        val h = nativeHandle
        return h != 0L && nativeUpdateFilterPreview(
            h, kind, hueDeg, saturation, brightness, blurRadiusPx, halftoneCellPx, aberrationPx,
            useCurves, c0, c1, c2, c3
        )
    }

    fun applyLiquifyStepOnGlThread(
        mode: Int,
        brushX: Float,
        brushY: Float,
        deltaX: Float,
        deltaY: Float,
        radius: Float,
        strength: Float,
        distortion: Float,
    ): Boolean {
        val h = nativeHandle
        return h != 0L && nativeApplyLiquifyStep(
            h, mode, brushX, brushY, deltaX, deltaY, radius, strength, distortion
        )
    }

    fun resetLiquifyPreviewOnGlThread(): Boolean {
        val h = nativeHandle
        return h != 0L && nativeResetLiquifyPreview(h)
    }

    fun commitEffectSessionOnGlThread(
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
    ): Boolean {
        val h = nativeHandle
        return h != 0L && nativeCommitEffectSession(
            h, isLiquify, kind, hueDeg, saturation, brightness, blurRadiusPx, halftoneCellPx,
            aberrationPx, useCurves, c0, c1, c2, c3
        )
    }

    fun cancelEffectSessionOnGlThread() {
        val h = nativeHandle
        if (h != 0L) nativeCancelEffectSession(h)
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
    private external fun nativeSetFlipbookLayer(handle: Long, layerId: Int, onionSkin: Boolean): Boolean
    private external fun nativeAddFlipbookLayer(handle: Long): Int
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
    private external fun nativeRetireDocument(handle: Long, thumbnailWebp: ByteArray?): Boolean
    private external fun nativeManifestJson(handle: Long): String
    private external fun nativeExportArtdoc(handle: Long, destPath: String): Boolean
    private external fun nativeExportPng(handle: Long, destPath: String): Boolean
    private external fun nativeExportFlipbookFramePng(handle: Long, layerId: Int, directory: String, destPath: String): Boolean
    private external fun nativePrepareFlipbookSequence(handle: Long, directory: String, ids: IntArray): Long
    private external fun nativeExportFlipbookSequenceFrame(handle: Long, directory: String, ids: IntArray, generation: Long, id: Int, dest: String): Boolean
    private external fun nativeCheckFlipbookSequence(handle: Long, directory: String, ids: IntArray, generation: Long): Boolean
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
    private external fun nativeSetQuickShapeEnabled(handle: Long, enabled: Boolean)
    private external fun nativeTriggerQuickShapeSnap(
        handle: Long,
        logicalWidth: Int,
        logicalHeight: Int,
        targetFboId: Int,
        bufferWidth: Int,
        bufferHeight: Int,
        transform: FloatArray,
    ): Int
    private external fun nativeSetGuideMode(handle: Long, mode: Int)
    private external fun nativeBeginEffectSession(handle: Long): Boolean
    private external fun nativeUpdateFilterPreview(
        handle: Long,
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
    ): Boolean
    private external fun nativeApplyLiquifyStep(
        handle: Long,
        mode: Int,
        brushX: Float,
        brushY: Float,
        deltaX: Float,
        deltaY: Float,
        radius: Float,
        strength: Float,
        distortion: Float,
    ): Boolean
    private external fun nativeResetLiquifyPreview(handle: Long): Boolean
    private external fun nativeCommitEffectSession(
        handle: Long,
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
    ): Boolean
    private external fun nativeCancelEffectSession(handle: Long)
}
