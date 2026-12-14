package com.artistso.kravation.studio

import android.graphics.Bitmap
import android.net.Uri
import android.os.Build
import androidx.activity.compose.BackHandler
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.defaultMinSize
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.safeDrawing
import androidx.compose.foundation.layout.safeGestures
import androidx.compose.foundation.layout.union
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.RowScope
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Icon
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.ArrowBack
import androidx.compose.material.icons.outlined.FormatColorReset
import androidx.compose.material.icons.outlined.Brush
import androidx.compose.material.icons.outlined.Colorize
import androidx.compose.material.icons.outlined.GridOn
import androidx.compose.material.icons.outlined.Layers
import androidx.compose.material.icons.outlined.Redo
import androidx.compose.material.icons.outlined.Settings
import androidx.compose.material.icons.outlined.Tune
import androidx.compose.material.icons.outlined.Undo
import androidx.compose.material.icons.outlined.AutoAwesome
import androidx.compose.material.icons.outlined.BugReport
import androidx.compose.material.icons.outlined.Visibility
import androidx.compose.material.icons.outlined.VisibilityOff
import androidx.compose.material.icons.outlined.KeyboardArrowUp
import androidx.compose.material.icons.outlined.KeyboardArrowDown
import androidx.compose.material.icons.outlined.Add
import androidx.compose.material.icons.outlined.Remove
import androidx.compose.material.icons.outlined.MoreHoriz
import androidx.compose.material.icons.outlined.Close
import androidx.compose.material.icons.outlined.CenterFocusStrong
import androidx.compose.material.icons.outlined.ContentCopy
import androidx.compose.material.icons.outlined.Palette
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.Slider
import androidx.compose.material3.SliderDefaults
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.mutableStateMapOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.ExperimentalComposeUiApi
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.graphics.toArgb
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.progressBarRangeInfo
import androidx.compose.ui.semantics.ProgressBarRangeInfo
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.semantics.selected
import androidx.compose.ui.semantics.setProgress
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.input.pointer.pointerInteropFilter
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalLayoutDirection
import androidx.compose.ui.unit.IntOffset
import androidx.lifecycle.compose.LocalLifecycleOwner
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.LifecycleEventObserver
import com.artistso.kravation.bridge.LayerSnapshot
import com.artistso.kravation.bridge.NativeRendererBridge
import com.artistso.kravation.debug.DebugOverlay
import com.artistso.kravation.debug.DiagnosticLogBuffer
import com.artistso.kravation.debug.KravationDebugger
import com.artistso.kravation.gallery.GalleryProject
import com.artistso.kravation.input.LowLatencyCanvasView
import com.artistso.kravation.ui.HiveCellShape
import com.artistso.kravation.ui.HivePanelShape
import com.artistso.kravation.ui.HiveGold
import com.artistso.kravation.ui.HiveLine
import com.artistso.kravation.ui.HiveMuted
import com.artistso.kravation.ui.HiveText
import com.artistso.kravation.ui.HivePanelBrush
import com.artistso.kravation.ui.HiveRaised
import com.artistso.kravation.ui.HiveSelected
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.ByteArrayOutputStream
import java.io.File
import kotlin.math.cos
import kotlin.math.sin
import kotlin.math.roundToInt

private val Line = HiveLine
private val Accent = HiveGold
private val Muted = HiveMuted
private val TextBright = HiveText

@OptIn(ExperimentalComposeUiApi::class, ExperimentalLayoutApi::class)
@Composable
fun ArtStudioScreen(
    project: GalleryProject,
    nativeBridge: NativeRendererBridge,
    onClose: () -> Unit,
) {
    val context = LocalContext.current
    val lifecycleOwner = LocalLifecycleOwner.current
    val scope = rememberCoroutineScope()
    var canvasView by remember { mutableStateOf<LowLatencyCanvasView?>(null) }
    var ui by remember { mutableStateOf(CanvasUiState()) }
    var layers by remember { mutableStateOf(emptyList<LayerSnapshot>()) }
    var names by remember {
        mutableStateOf(project.manifest.layers.associate { it.id to it.name })
    }
    var undoCount by remember { mutableIntStateOf(0) }
    var redoCount by remember { mutableIntStateOf(0) }
    var notice by remember { mutableStateOf<String?>(null) }
    var retiring by remember { mutableStateOf(false) }
    var exportingFrame by remember { mutableStateOf(false) }
    var pendingFrameExport by rememberSaveable(project.directory.absolutePath) { mutableIntStateOf(0) }
    var pendingSequenceFrames by rememberSaveable(project.directory.absolutePath) { mutableStateOf(intArrayOf()) }
    var sequenceJob by remember { mutableStateOf<Job?>(null) }
    var sequenceProgress by remember { mutableIntStateOf(0) }
    var sequenceTotal by remember { mutableIntStateOf(0) }
    var flipbookOpen by remember { mutableStateOf(false) }
    var flipbookPlaying by remember { mutableStateOf(false) }
    var flipbookOnion by remember { mutableStateOf(false) }
    var flipbookFps by remember { mutableIntStateOf(6) }
    val currentLayers by rememberUpdatedState(layers)
    var viewportTick by remember { mutableIntStateOf(0) }
    val brushPrefs = remember(context) { context.getSharedPreferences("brush_slots", android.content.Context.MODE_PRIVATE) }
    var brushSlots by remember { mutableStateOf((0 until 4).map { BrushSlot.decode(brushPrefs.getString("slot_$it", null)) }) }
    var selectedBrushSlot by remember { mutableIntStateOf(0) }
    val hivePrefs = remember(context) { context.getSharedPreferences("hive_palette", android.content.Context.MODE_PRIVATE) }
    var hiveX by remember { mutableFloatStateOf(hivePrefs.getFloat("x", 0.13f).coerceIn(0f, 1f)) }
    var hiveY by remember { mutableFloatStateOf(hivePrefs.getFloat("y", 0.57f).coerceIn(0f, 1f)) }
    var hiveExpanded by remember { mutableStateOf(false) }
    var hiveTouchEffects by remember { mutableStateOf(hivePrefs.getBoolean("touch_effects", true)) }
    var quickChoice by remember { mutableStateOf<HiveChoice?>(null) }
    var quickBranch by remember { mutableStateOf(HiveBranch.Root) }
    var panelAnchor by remember { mutableStateOf<Offset?>(null) }
    val detachedCells = remember(hivePrefs) {
        mutableStateMapOf<HiveChoice, Offset>().apply {
            HiveChoice.entries.forEach { choice ->
                if (hivePrefs.getBoolean("detached_${choice.name}", false)) {
                    val x = hivePrefs.getFloat("${choice.name}_x", 0.5f)
                    val y = hivePrefs.getFloat("${choice.name}_y", 0.5f)
                    if (x.isFinite() && y.isFinite()) put(choice, Offset(x.coerceIn(0f, 1f), y.coerceIn(0f, 1f)))
                }
            }
        }
    }
    val guideMatrix = remember { FloatArray(9) { if (it == 0 || it == 4 || it == 8) 1f else 0f } }

    fun pushFilterPreview(draft: FilterDraft) {
        if (draft.tab == EffectPanelTab.Liquify) return
        canvasView?.updateFilterPreview(
            kind = draft.tab.filterKind,
            hueDeg = draft.hueDeg,
            saturation = draft.saturation,
            brightness = draft.brightness,
            blurRadiusPx = draft.blurRadiusPx,
            halftoneCellPx = draft.halftoneCellPx,
            aberrationPx = draft.aberrationPx,
            useCurves = draft.useCurves,
            c0 = 0f,
            c1 = draft.curveShadow,
            c2 = draft.curveHighlight,
            c3 = 1f,
        )
    }

    fun closeEffectSession(commit: Boolean) {
        if (!ui.effectActive) return
        val draft = ui.filter
        if (commit) {
            canvasView?.commitEffectSession(
                isLiquify = draft.tab == EffectPanelTab.Liquify,
                kind = draft.tab.filterKind.coerceAtLeast(0),
                hueDeg = draft.hueDeg,
                saturation = draft.saturation,
                brightness = draft.brightness,
                blurRadiusPx = draft.blurRadiusPx,
                halftoneCellPx = draft.halftoneCellPx,
                aberrationPx = draft.aberrationPx,
                useCurves = draft.useCurves,
                c0 = 0f,
                c1 = draft.curveShadow,
                c2 = draft.curveHighlight,
                c3 = 1f,
            )
        } else {
            canvasView?.cancelEffectSession()
        }
        ui = ui.copy(effectActive = false, popover = null, filter = FilterDraft())
    }

    fun stopFlipbookPlayback() {
        flipbookPlaying = false
        canvasView?.setFlipbookPlaying(false)
    }

    fun openFlipbook() {
        if (!flipbookSupportsCanvas(project.manifest.width, project.manifest.height)) {
            notice = "Flipbook canvas limit: 96 tiles"
            return
        }
        val frame = layers.firstOrNull { it.selected } ?: layers.lastOrNull()
        val view = canvasView
        if (frame == null || view == null) { notice = "Canvas not ready"; return }
        notice = null
        view.changeFlipbookLayer(frame.id) { ok ->
            if (ok) {
                flipbookOpen = true
                ui = ui.copy(popover = null, eyedropperArmed = false)
                quickChoice = null
            } else notice = "Canvas busy"
        }
    }

    fun closeFlipbook() {
        stopFlipbookPlayback()
        val view = canvasView ?: return
        view.changeFlipbookLayer(0) { ok ->
            if (ok) { flipbookOpen = false; flipbookOnion = false; notice = null }
            else notice = "Canvas busy"
        }
    }

    LaunchedEffect(flipbookPlaying, flipbookOpen, flipbookFps) {
        if (flipbookPlaying && flipbookOpen) {
            val frames = flipbookFrames(currentLayers)
            val initial = frames.indexOfFirst { it.selected }
            val anchor = android.os.SystemClock.uptimeMillis()
            while (isActive && flipbookPlaying && flipbookOpen) {
                delay(16) // Recheck busy renderers without queueing old frames.
                val index = flipbookFrameAt(initial, frames.size,
                    android.os.SystemClock.uptimeMillis() - anchor, flipbookFps) ?: continue
                val target = frames[index].id
                if (currentLayers.firstOrNull { it.selected }?.id != target) {
                    canvasView?.changeFlipbookLayer(target, onionSkin = flipbookOnion, playback = true) { }
                }
            }
        }
    }

    BackHandler(enabled = retiring || exportingFrame || ui.debugOpen || ui.popover != null || quickChoice != null || hiveExpanded || flipbookOpen) {
        when {
            retiring -> Unit
            exportingFrame -> sequenceJob?.cancel() ?: Unit
            ui.debugOpen -> ui = ui.copy(debugOpen = false)
            ui.effectActive -> closeEffectSession(commit = false)
            ui.popover != null -> ui = ui.copy(popover = null)
            quickChoice != null -> {
                val parent = quickBranch.parent()
                if (parent == null) quickChoice = null else quickBranch = parent
            }
            hiveExpanded -> hiveExpanded = false
            flipbookOpen -> closeFlipbook()
            else -> Unit
        }
    }

    val exportDoc = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/octet-stream")) { uri ->
        if (uri == null) return@rememberLauncherForActivityResult
        scope.launch {
            val webp = encodeThumbnail(nativeBridge)
            if (!nativeBridge.flushPendingSaves(webp)) {
                notice = "Save failed"
                KravationDebugger.log(DiagnosticLogBuffer.Level.ERROR, "Storage", "Export blocked: pending document save failed")
                return@launch
            }
            val cache = File(context.cacheDir, "export.artdoc")
            val ok = withContext(Dispatchers.IO) {
                val exported = nativeBridge.exportArtdoc(cache.absolutePath)
                if (!exported) return@withContext false
                context.contentResolver.openOutputStream(uri)?.use { out ->
                    cache.inputStream().use { it.copyTo(out) }
                }
                cache.delete()
                true
            }
            if (!ok) notice = "Export failed"
        }
    }
    val exportPng = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("image/png")) { uri ->
        if (uri == null) return@rememberLauncherForActivityResult
        scope.launch {
            val ok = writePng(context, nativeBridge, uri)
            if (!ok) notice = "Export failed"
        }
    }

    val exportFlipbookFrame = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("image/png")) { uri ->
        val frameId = pendingFrameExport
        pendingFrameExport = 0
        if (uri == null || frameId <= 0) return@rememberLauncherForActivityResult
        val view = canvasView
        if (view == null || !view.beginFlipbookFrameExport()) {
            notice = "Canvas busy"
            return@rememberLauncherForActivityResult
        }
        exportingFrame = true
        scope.launch {
            try {
                if (!writeFlipbookFramePng(context, nativeBridge, project.directory.absolutePath, frameId, uri)) {
                    notice = "Frame export failed"
                    KravationDebugger.log(DiagnosticLogBuffer.Level.ERROR, "Storage", "Flipbook frame export failed")
                } else notice = null
            } finally {
                view.endFlipbookFrameExport()
                exportingFrame = false
            }
        }
    }

    val exportFlipbookSequence = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/zip")) { uri ->
        val ids = pendingSequenceFrames
        pendingSequenceFrames = intArrayOf()
        if (uri == null || ids.isEmpty()) return@rememberLauncherForActivityResult
        val view = canvasView
        if (view == null || !view.beginFlipbookFrameExport()) {
            notice = "Canvas busy"
            return@rememberLauncherForActivityResult
        }
        exportingFrame = true
        sequenceProgress = 0
        sequenceTotal = ids.size
        sequenceJob = scope.launch {
            try {
                if (!writeFlipbookSequenceZip(context, nativeBridge, project.directory.absolutePath, ids, uri) {
                    sequenceProgress = it
                }) {
                    notice = "Sequence export failed"
                    KravationDebugger.log(DiagnosticLogBuffer.Level.ERROR, "Storage", "Flipbook sequence export failed")
                } else notice = null
            } catch (cancelled: CancellationException) {
                notice = "Sequence cancelled"
                throw cancelled
            } finally {
                view.endFlipbookFrameExport()
                exportingFrame = false
                sequenceJob = null
                sequenceTotal = 0
            }
        }
    }

    fun leave() {
        if (retiring || exportingFrame) return
        stopFlipbookPlayback()
        if (ui.effectActive) closeEffectSession(commit = false)
        val webp = encodeThumbnail(nativeBridge)
        retiring = true
        val complete: (Boolean) -> Unit = { success ->
            retiring = false
            if (success) onClose() else {
                notice = "Save failed"
                KravationDebugger.log(DiagnosticLogBuffer.Level.ERROR, "Storage", "Project not closed: pending document save failed or stroke is active")
            }
        }
        val view = canvasView
        if (view != null) view.retireDocument(webp, complete) else complete(nativeBridge.retireDocument(webp))
    }

    DisposableEffect(lifecycleOwner) {
        val observer = LifecycleEventObserver { _, event ->
            if (event == Lifecycle.Event.ON_PAUSE) {
                sequenceJob?.cancel()
                stopFlipbookPlayback()
                val webp = encodeThumbnail(nativeBridge)
                if (!nativeBridge.flushPendingSaves(webp)) {
                    KravationDebugger.log(DiagnosticLogBuffer.Level.ERROR, "Storage", "Pause flush failed or a stroke was active")
                }
            }
        }
        lifecycleOwner.lifecycle.addObserver(observer)
        onDispose { lifecycleOwner.lifecycle.removeObserver(observer) }
    }

    LaunchedEffect(ui.tool, ui.sizePx, ui.opacity, ui.spacing, ui.hardness, ui.pressure, ui.color,
        ui.shapeId, ui.grainId, ui.grainScale, ui.grainBlend, ui.followAngle) {
        val curves = FloatArray(8)
        val response = ui.pressure.coerceIn(0f, 1f)
        val sizeCurve = floatArrayOf(1f - response * 0.8f, 0.45f, 0.78f, 1f)
        val alphaCurve = floatArrayOf(0.25f + (1f - response) * 0.45f, 0.62f, 0.86f, 1f)
        sizeCurve.copyInto(curves, 0)
        alphaCurve.copyInto(curves, 4)
        nativeBridge.applyBrushPreset(
            baseRadiusPx = ui.sizePx,
            spacingRatio = ui.spacing,
            grainScale = ui.grainScale,
            grainTexturized = ui.hardness < 0.97f,
            followStrokeAngle = ui.followAngle,
            pressureCurves = curves,
            grainContrast = (1f - ui.hardness) * 1.7f,
            grainBlend = ui.grainBlend,
            shapeId = ui.shapeId,
            grainId = ui.grainId,
            srgbR = ui.color.red,
            srgbG = ui.color.green,
            srgbB = ui.color.blue,
            opacity = ui.opacity,
        )
        canvasView?.setEraser(ui.tool == StudioTool.Eraser)
    }

    BoxWithConstraints(modifier = Modifier.fillMaxSize().background(Color(0xFF111210))) {
        val density = LocalDensity.current
        val screenW = constraints.maxWidth.toFloat().coerceAtLeast(1f)
        val screenH = constraints.maxHeight.toFloat().coerceAtLeast(1f)
        val cellW = with(density) { 66.dp.toPx() }
        val cellH = with(density) { 58.dp.toPx() }
        val insets = WindowInsets.safeDrawing.union(WindowInsets.safeGestures)
        val layoutDirection = LocalLayoutDirection.current
        val margin = with(density) { 8.dp.toPx() }
        val left = (insets.getLeft(density, layoutDirection).toFloat() + margin).coerceAtMost(screenW / 2f)
        val top = (insets.getTop(density).toFloat() + margin).coerceAtMost(screenH / 2f)
        val right = (screenW - insets.getRight(density, layoutDirection) - margin).coerceAtLeast(screenW / 2f)
        val bottom = (screenH - insets.getBottom(density) - margin).coerceAtLeast(screenH / 2f)
        val safeBounds = HiveBounds(left, top, right, bottom)
        val radiusX = if (hiveExpanded) cellW * 1.25f else cellW / 2f
        val radiusY = if (hiveExpanded) cellH * 1.5f else cellH / 2f
        val centerX = clampHiveCenter(hiveX * screenW, left, right, radiusX)
        val centerY = clampHiveCenter(hiveY * screenH, top, bottom, radiusY)
        fun panelModifier(desiredWidth: Dp): Modifier {
            val placement = placeHivePanel(
                safeBounds, panelAnchor?.let { clampHiveCenter(it.x * screenW, left, right, cellW / 2f) } ?: centerX,
                panelAnchor?.let { clampHiveCenter(it.y * screenH, top, bottom, cellH / 2f) } ?: centerY, cellW / 2f, cellH / 2f,
                with(density) { desiredWidth.toPx() }, with(density) { 220.dp.toPx() },
                with(density) { 8.dp.toPx() },
            )
            return Modifier.offset { IntOffset(placement.x.roundToInt(), placement.y.roundToInt()) }
                .width(with(density) { placement.width.toDp() })
                .heightIn(max = with(density) { placement.maxHeight.toDp() })
        }
        AndroidView(
            factory = { ctx ->
                LowLatencyCanvasView(ctx, nativeBridge).apply {
                    setDocumentCanvasSize(project.manifest.width, project.manifest.height)
                }
            },
            modifier = Modifier.fillMaxSize(),
            update = { view ->
                canvasView = view
                view.setDocumentCanvasSize(project.manifest.width, project.manifest.height)
                view.eyedropperArmed = ui.eyedropperArmed
                view.setQuickShape(ui.quickShapeEnabled)
                view.setGuideMode(ui.guideMode.nativeId)
                view.liquifyActive = ui.effectActive && ui.filter.tab == EffectPanelTab.Liquify
                view.liquifyMode = ui.filter.liquifyMode.nativeId
                view.liquifyRadiusPx = ui.filter.liquifyRadiusPx
                view.liquifyStrength = ui.filter.liquifyStrength
                view.liquifyDistortion = ui.filter.liquifyDistortion
                view.onViewportChanged = { _, _, _, _, _, _ ->
                    view.copyCanvasToScreenMatrix(guideMatrix)
                    viewportTick++
                }
                view.onColorSampled = { argb ->
                    ui = ui.copy(eyedropperArmed = false).withColor(Color(argb))
                }
                view.onHistoryChanged = { undo, redo ->
                    undoCount = undo
                    redoCount = redo
                }
                view.onLayersChanged = { incoming ->
                    val next = names.toMutableMap()
                    incoming.forEach { layer ->
                        if (layer.id !in next) next[layer.id] = "Layer ${layer.id}"
                    }
                    next.keys.retainAll(incoming.map { it.id }.toSet())
                    names = next
                    layers = incoming
                }
            },
            onRelease = { view ->
                if (canvasView === view) canvasView = null
                view.release()
            },
        )

        PerspectiveGuideOverlay(
            mode = ui.guideMode,
            canvasWidth = project.manifest.width.toFloat(),
            canvasHeight = project.manifest.height.toFloat(),
            canvasToScreen = guideMatrix,
            viewportTick = viewportTick,
        )

        fun cellCenter(choice: HiveChoice): Offset {
            val pos = detachedCells[choice]
            return if (pos != null) Offset(
                clampHiveCenter(pos.x * screenW, left, right, cellW / 2f),
                clampHiveCenter(pos.y * screenH, top, bottom, cellH / 2f),
            ) else Offset(centerX, centerY)
        }
        fun saveDetached(choice: HiveChoice, position: Offset) {
            val normalized = Offset(
                clampHiveCenter(position.x, left, right, cellW / 2f) / screenW,
                clampHiveCenter(position.y, top, bottom, cellH / 2f) / screenH,
            )
            detachedCells[choice] = normalized
            hivePrefs.edit().putBoolean("detached_${choice.name}", true)
                .putFloat("${choice.name}_x", normalized.x).putFloat("${choice.name}_y", normalized.y).apply()
        }
        fun attach(choice: HiveChoice) {
            detachedCells.remove(choice)
            hivePrefs.edit().remove("detached_${choice.name}").remove("${choice.name}_x").remove("${choice.name}_y").apply()
            if (quickChoice == choice) quickChoice = null
        }
        fun openQuick(choice: HiveChoice) {
            if (flipbookPlaying) stopFlipbookPlayback()
            if (flipbookOpen && (choice == HiveChoice.Effects || choice == HiveChoice.Layers)) {
                notice = "Close flipbook for layers and effects"; return
            }
            if (ui.effectActive) closeEffectSession(commit = false)
            ui = when (choice) {
                HiveChoice.Brush -> ui.copy(tool = StudioTool.Brush, popover = null)
                HiveChoice.Eraser -> ui.copy(tool = StudioTool.Eraser, popover = null)
                else -> ui.copy(popover = null)
            }
            hiveExpanded = false
            quickChoice = if (quickChoice == choice) null else choice
            quickBranch = HiveBranch.Root
        }
        fun openDetails(choice: HiveChoice, effectTab: EffectPanelTab = EffectPanelTab.Hsb) {
            val anchor = cellCenter(choice)
            panelAnchor = Offset(anchor.x / screenW, anchor.y / screenH)
            quickChoice = null
            when (choice) {
                HiveChoice.Brush, HiveChoice.Eraser -> ui = ui.copy(popover = StudioPopover.Brush)
                HiveChoice.Color -> ui = ui.copy(popover = StudioPopover.Color)
                HiveChoice.Layers -> ui = ui.copy(popover = StudioPopover.Layers)
                HiveChoice.Actions -> ui = ui.copy(popover = StudioPopover.Actions)
                HiveChoice.Effects -> {
                    canvasView?.beginEffectSession()
                    ui = ui.copy(effectActive = true, popover = StudioPopover.Adjustments, filter = FilterDraft(tab = effectTab))
                }
            }
        }
        HivePalette(
            centerX = centerX, centerY = centerY, cellWidthPx = cellW, cellHeightPx = cellH,
            expanded = hiveExpanded, color = ui.color,
            brushSelected = ui.tool == StudioTool.Brush && !ui.effectActive,
            eraserSelected = ui.tool == StudioTool.Eraser && !ui.effectActive,
            detached = detachedCells.keys.toSet(), touchEffects = hiveTouchEffects,
            onDetach = { choice, dx, dy ->
                val item = hiveItems.first { it.choice == choice }
                quickChoice = null
                saveDetached(choice, Offset(centerX + item.x * cellW + dx, centerY + item.y * cellH + dy))
            },
            onToggle = {
                if (ui.effectActive) closeEffectSession(commit = false)
                ui = ui.copy(popover = null)
                quickChoice = null
                hiveExpanded = !hiveExpanded
            },
            onMove = { dx, dy ->
                hiveX = (clampHiveCenter(clampHiveCenter(hiveX * screenW, left, right, radiusX) + dx,
                    left, right, radiusX) / screenW).coerceIn(0f, 1f)
                hiveY = (clampHiveCenter(clampHiveCenter(hiveY * screenH, top, bottom, radiusY) + dy,
                    top, bottom, radiusY) / screenH).coerceIn(0f, 1f)
            },
            onMoveEnd = { hivePrefs.edit().putFloat("x", hiveX).putFloat("y", hiveY).apply() },
            onChoose = { openQuick(it) },
        )
        hiveItems.forEach { item ->
            if (item.choice in detachedCells) {
                val position = cellCenter(item.choice)
                DetachedHiveCell(item, position.x, position.y, cellW, cellH,
                    selected = !ui.effectActive && ((item.choice == HiveChoice.Brush && ui.tool == StudioTool.Brush) ||
                        (item.choice == HiveChoice.Eraser && ui.tool == StudioTool.Eraser)),
                    swatch = if (item.choice == HiveChoice.Color) ui.color else null,
                    touchEffects = hiveTouchEffects,
                    onChoose = { openQuick(item.choice) },
                    onMove = { dx, dy ->
                        val pos = cellCenter(item.choice)
                        detachedCells[item.choice] = Offset(
                            clampHiveCenter(pos.x + dx, left, right, cellW / 2f) / screenW,
                            clampHiveCenter(pos.y + dy, top, bottom, cellH / 2f) / screenH,
                        )
                        quickChoice = null
                    },
                    onMoveEnd = {
                        val pos = cellCenter(item.choice)
                        if (shouldReconnect(pos.x, pos.y, centerX, centerY,
                                centerX + item.x * cellW, centerY + item.y * cellH, cellW * 0.7f)) {
                            attach(item.choice)
                        } else saveDetached(item.choice, pos)
                    },
                    onAttach = { attach(item.choice) },
                )
            }
        }
        quickChoice?.let { choice ->
            val anchor = cellCenter(choice)
            val close = HiveQuickAction("Close", Icons.Outlined.Close) { quickChoice = null }
            val back = HiveQuickAction("Back", Icons.Outlined.ArrowBack) { quickBranch = quickBranch.parent() ?: HiveBranch.Root }
            val more = HiveQuickAction("More", Icons.Outlined.MoreHoriz) { quickBranch = HiveBranch.More }
            val details = HiveQuickAction("Details", Icons.Outlined.Tune) { openDetails(choice) }
            val selectedLayer = layers.firstOrNull { it.selected }
            fun layerEdit(block: (LayerSnapshot) -> Unit) { selectedLayer?.let(block) }
            fun actionsFor(branch: HiveBranch): List<HiveQuickAction> = when (branch) {
                HiveBranch.Root -> when (choice) {
                    HiveChoice.Brush, HiveChoice.Eraser -> listOf(
                        HiveQuickAction("Size −", Icons.Outlined.Remove) { ui = ui.copy(sizePx = (ui.sizePx / 1.3f).coerceAtLeast(0.5f)) },
                        HiveQuickAction("Size +", Icons.Outlined.Add) { ui = ui.copy(sizePx = (ui.sizePx * 1.3f).coerceAtMost(256f)) },
                        HiveQuickAction("${(ui.opacity * 100).roundToInt()}%", Icons.Outlined.Tune) {
                            ui = ui.copy(opacity = if (ui.opacity > 0.76f) 0.75f else if (ui.opacity > 0.51f) 0.5f else if (ui.opacity > 0.26f) 0.25f else 1f)
                        }, more, close,
                    )
                    HiveChoice.Color -> listOf(
                        HiveQuickAction("Recent", Icons.Outlined.Palette, swatch = ui.recentColors.getOrNull(1)) { ui.recentColors.getOrNull(1)?.let { ui = ui.withColor(it) } },
                        HiveQuickAction("Pick", Icons.Outlined.Colorize) {
                            if (flipbookOpen) notice = "Picker unavailable in flipbook"
                            else { ui = ui.copy(eyedropperArmed = true); quickChoice = null }
                        },
                        HiveQuickAction("Black", Icons.Outlined.Palette, swatch = Color.Black) { ui = ui.withColor(Color.Black) }, more, close,
                    )
                    HiveChoice.Layers -> listOf(
                        HiveQuickAction("Add", Icons.Outlined.Add) { canvasView?.editDocument { canvasView?.glAddLayer() } },
                        HiveQuickAction("Copy", Icons.Outlined.ContentCopy) { layerEdit { layer -> canvasView?.editDocument { canvasView?.glDuplicateLayer(layer.id) } } },
                        HiveQuickAction("Visible", Icons.Outlined.Visibility, selected = selectedLayer?.visible == true) { layerEdit { layer -> canvasView?.editDocument { canvasView?.glSetLayerVisible(layer.id, !layer.visible) } } }, more, close,
                    )
                    HiveChoice.Effects -> listOf(
                        HiveQuickAction("HSB", Icons.Outlined.Tune) { openDetails(choice, EffectPanelTab.Hsb) },
                        HiveQuickAction("Blur", Icons.Outlined.AutoAwesome) { openDetails(choice, EffectPanelTab.Blur) },
                        HiveQuickAction("Liquify", Icons.Outlined.AutoAwesome) { openDetails(choice, EffectPanelTab.Liquify) }, more, close,
                    )
                    HiveChoice.Actions -> listOf(
                        HiveQuickAction("Undo", Icons.Outlined.Undo) { canvasView?.requestUndo() },
                        HiveQuickAction("Redo", Icons.Outlined.Redo) { canvasView?.requestRedo() },
                        HiveQuickAction("Fit", Icons.Outlined.CenterFocusStrong) { canvasView?.fitToScreen() }, more, close,
                    )
                }
                HiveBranch.More -> when (choice) {
                    HiveChoice.Brush, HiveChoice.Eraser -> listOf(
                        HiveQuickAction("Presets", Icons.Outlined.Brush) { quickBranch = HiveBranch.Presets },
                        HiveQuickAction("Tip", Icons.Outlined.Brush) { quickBranch = HiveBranch.Tips },
                        HiveQuickAction("Grain", Icons.Outlined.AutoAwesome) { quickBranch = HiveBranch.Grain }, details, back,
                    )
                    HiveChoice.Color -> {
                        val recent2 = ui.recentColors.getOrNull(2)
                        val recent3 = ui.recentColors.getOrNull(3)
                        listOf(
                            HiveQuickAction("White", Icons.Outlined.Palette, selected = ui.color == Color.White, swatch = Color.White) { ui = ui.withColor(Color.White) },
                            HiveQuickAction("Recent 2", Icons.Outlined.Palette, swatch = recent2) { recent2?.let { ui = ui.withColor(it) } },
                            HiveQuickAction("Recent 3", Icons.Outlined.Palette, swatch = recent3) { recent3?.let { ui = ui.withColor(it) } }, details, back,
                        )
                    }
                    HiveChoice.Layers -> listOf(
                        HiveQuickAction("Up", Icons.Outlined.KeyboardArrowUp) { layerEdit { layer -> canvasView?.editDocument { canvasView?.glMoveLayer(layer.id, 1) } } },
                        HiveQuickAction("Down", Icons.Outlined.KeyboardArrowDown) { layerEdit { layer -> canvasView?.editDocument { canvasView?.glMoveLayer(layer.id, -1) } } },
                        HiveQuickAction("Options", Icons.Outlined.Layers) { quickBranch = HiveBranch.LayerFlags }, details, back,
                    )
                    HiveChoice.Effects -> listOf(
                        HiveQuickAction("Halftone", Icons.Outlined.AutoAwesome) { openDetails(choice, EffectPanelTab.Halftone) },
                        HiveQuickAction("Chromatic", Icons.Outlined.AutoAwesome) { openDetails(choice, EffectPanelTab.Chromatic) },
                        HiveQuickAction("Liquify", Icons.Outlined.AutoAwesome) { openDetails(choice, EffectPanelTab.Liquify) }, details, back,
                    )
                    HiveChoice.Actions -> listOf(
                        HiveQuickAction("Guides", Icons.Outlined.GridOn) {
                            panelAnchor = Offset(anchor.x / screenW, anchor.y / screenH)
                            quickChoice = null; ui = ui.copy(popover = StudioPopover.Guides)
                        },
                        HiveQuickAction("Debug", Icons.Outlined.BugReport) { quickChoice = null; ui = ui.copy(debugOpen = true) },
                        HiveQuickAction("Flipbook", Icons.Outlined.Layers, selected = flipbookOpen) {
                            if (flipbookOpen) closeFlipbook() else openFlipbook()
                        }, details, back,
                    )
                }
                HiveBranch.Presets -> CanvasUiState.presets.mapIndexed { index, preset ->
                    HiveQuickAction(listOf("Pen", "Airbrush", "Charcoal", "Marker")[index], Icons.Outlined.Brush,
                        selected = ui.presetName == preset.name) { ui = ui.withPreset(preset) }
                } + back
                HiveBranch.Tips -> listOf(
                    HiveQuickAction("Round", Icons.Outlined.Brush, selected = ui.shapeId == 0) { ui = ui.copy(shapeId = 0, presetName = "Custom") },
                    HiveQuickAction("Soft", Icons.Outlined.Brush, selected = ui.shapeId == 1) { ui = ui.copy(shapeId = 1, presetName = "Custom") },
                    HiveQuickAction("Rough", Icons.Outlined.Brush, selected = ui.shapeId == 2) { ui = ui.copy(shapeId = 2, presetName = "Custom") },
                    HiveQuickAction("Follow", Icons.Outlined.Tune, selected = ui.followAngle) { ui = ui.copy(followAngle = !ui.followAngle, presetName = "Custom") }, back,
                )
                HiveBranch.Grain -> listOf(
                    HiveQuickAction("Paper", Icons.Outlined.AutoAwesome, selected = ui.grainId == 0) { ui = ui.copy(grainId = 0, presetName = "Custom") },
                    HiveQuickAction("Tooth", Icons.Outlined.AutoAwesome, selected = ui.grainId == 1) { ui = ui.copy(grainId = 1, presetName = "Custom") },
                    HiveQuickAction("Blend −", Icons.Outlined.Remove) { ui = ui.copy(grainBlend = (ui.grainBlend - 0.1f).coerceAtLeast(0f), presetName = "Custom") },
                    HiveQuickAction("Blend +", Icons.Outlined.Add) { ui = ui.copy(grainBlend = (ui.grainBlend + 0.1f).coerceAtMost(1f), presetName = "Custom") }, back,
                )
                HiveBranch.LayerFlags -> listOf(
                    HiveQuickAction("Alpha", Icons.Outlined.Layers, selected = selectedLayer?.alphaLock == true) { layerEdit { layer -> canvasView?.editDocument { canvasView?.glSetLayerAlphaLock(layer.id, !layer.alphaLock) } } },
                    HiveQuickAction("Clip", Icons.Outlined.Layers, selected = selectedLayer?.clippingMask == true) { layerEdit { layer -> canvasView?.editDocument { canvasView?.glSetLayerClipping(layer.id, !layer.clippingMask) } } },
                    HiveQuickAction("Opacity −", Icons.Outlined.Remove) { layerEdit { layer -> canvasView?.editDocument { canvasView?.glSetLayerOpacity(layer.id, (layer.opacity - 0.1f).coerceAtLeast(0f)) } } },
                    HiveQuickAction("Opacity +", Icons.Outlined.Add) { layerEdit { layer -> canvasView?.editDocument { canvasView?.glSetLayerOpacity(layer.id, (layer.opacity + 0.1f).coerceAtMost(1f)) } } }, back,
                )
            }
            HiveQuickMenu(anchor.x, anchor.y, cellW, cellH, safeBounds, hiveTint(choice),
                rootItems = actionsFor(HiveBranch.Root), items = actionsFor(quickBranch),
                touchEffects = hiveTouchEffects, branch = quickBranch)
        }

        if (ui.popover == StudioPopover.Actions) {
            Popover(panelModifier(240.dp), title = "ACTIONS", onClose = { ui = ui.copy(popover = null) }) {
                if (notice != null) Text(notice ?: "", color = Accent, fontSize = 11.sp)
                PanelSection("HISTORY")
                FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                    StudioChip("Undo $undoCount", false) { canvasView?.requestUndo() }
                    StudioChip("Redo $redoCount", false) { canvasView?.requestRedo() }
                    StudioChip("Pick", ui.eyedropperArmed) {
                        if (flipbookOpen) notice = "Picker unavailable in flipbook"
                        else ui = ui.copy(eyedropperArmed = !ui.eyedropperArmed, popover = null)
                    }
                }
                PanelSection("WORKSPACE")
                ActionRow(if (hiveTouchEffects) "Touch effects: On" else "Touch effects: Off") {
                    hiveTouchEffects = !hiveTouchEffects
                    hivePrefs.edit().putBoolean("touch_effects", hiveTouchEffects).apply()
                }
                if (detachedCells.isNotEmpty()) ActionRow("Reconnect all cells") { HiveChoice.entries.forEach { attach(it) } }
                ActionRow("Gallery") { leave() }
                if (!flipbookOpen) ActionRow("Layer flipbook") { openFlipbook() }
                ActionRow("Drawing guides") { ui = ui.copy(popover = StudioPopover.Guides) }
                ActionRow("Debugger") { ui = ui.copy(debugOpen = !ui.debugOpen, popover = null) }
                ActionRow("Fit to Screen") { canvasView?.fitToScreen() }
                PanelSection("EXPORT")
                ActionRow("Export .artdoc") {
                    ui = ui.copy(popover = null)
                    exportDoc.launch("${project.manifest.title}.artdoc")
                }
                ActionRow("Export PNG") {
                    if (flipbookOpen) notice = "Close flipbook to export painting PNG"
                    else { ui = ui.copy(popover = null); exportPng.launch("${project.manifest.title}.png") }
                }
                Text(
                    "${project.manifest.width}×${project.manifest.height}  ${project.manifest.dpi.toInt()} dpi\n${project.manifest.colorProfile.wire}  ${layers.size} layers",
                    color = Muted,
                    fontSize = 12.sp,
                    modifier = Modifier.padding(top = 8.dp),
                )
            }
        }
        if (ui.popover == StudioPopover.Guides) {
            Popover(panelModifier(260.dp), title = "DRAWING GUIDES", onClose = { ui = ui.copy(popover = null) }) {
                GuidesPanel(
                    quickShapeEnabled = ui.quickShapeEnabled,
                    guideMode = ui.guideMode,
                    onToggleQuickShape = {
                        ui = ui.copy(quickShapeEnabled = !ui.quickShapeEnabled)
                    },
                    onSelectGuide = { mode ->
                        canvasView?.copyCanvasToScreenMatrix(guideMatrix)
                        viewportTick++
                        ui = ui.copy(guideMode = mode)
                    },
                )
            }
        }
        if (ui.popover == StudioPopover.Adjustments) {
            Popover(panelModifier(296.dp), title = "ADJUSTMENTS", onClose = { closeEffectSession(commit = false) }) {
                AdjustmentsPanel(
                    draft = ui.filter,
                    onUpdate = { next ->
                        val switchedTab = next.tab != ui.filter.tab
                        ui = ui.copy(filter = next)
                        if (switchedTab && next.tab == EffectPanelTab.Liquify) {
                            canvasView?.resetLiquifyPreview()
                        } else if (next.tab != EffectPanelTab.Liquify) {
                            pushFilterPreview(next)
                        }
                    },
                    onResetLiquify = { canvasView?.resetLiquifyPreview() },
                    onApply = { closeEffectSession(commit = true) },
                    onCancel = { closeEffectSession(commit = false) },
                )
            }
        }
        if (ui.popover == StudioPopover.Brush) {
            Popover(panelModifier(280.dp), title = "BRUSH STUDIO", onClose = { ui = ui.copy(popover = null) }) {
                PanelSection(if (ui.tool == StudioTool.Eraser) "ERASER" else "BRUSH")
                SliderValueLabel("Size", if (ui.sizePx < 10f) "%.1f px".format(ui.sizePx) else "${ui.sizePx.roundToInt()} px")
                Slider(value = CanvasUiState.sizeToSlider(ui.sizePx),
                    onValueChange = { ui = ui.copy(sizePx = CanvasUiState.sliderToSize(it)) },
                    modifier = Modifier.semantics { contentDescription = "Brush size" }, colors = sliderColors())
                LabeledSlider("Opacity", ui.opacity, 0.02f, 1f) { ui = ui.copy(opacity = it) }
                PanelSection("PRESETS")
                FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                    CanvasUiState.presets.forEach { preset ->
                        StudioChip(preset.name, ui.presetName == preset.name) { ui = ui.withPreset(preset) }
                    }
                }
                PanelSection("RESPONSE")
                LabeledSlider("Spacing", ui.spacing, 0.02f, 0.4f) { ui = ui.copy(spacing = it, presetName = "Custom") }
                LabeledSlider("Hardness", ui.hardness, 0f, 1f) { ui = ui.copy(hardness = it, presetName = "Custom") }
                LabeledSlider("Pressure", ui.pressure, 0f, 1f) { ui = ui.copy(pressure = it) }
                PanelSection("TIP")
                FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                    listOf("Round", "Soft", "Rough").forEachIndexed { index, label ->
                        StudioChip(label, ui.shapeId == index) { ui = ui.copy(shapeId = index, presetName = "Custom") }
                    }
                }
                PanelSection("GRAIN")
                FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                    listOf("Paper", "Tooth").forEachIndexed { index, label ->
                        StudioChip(label, ui.grainId == index) { ui = ui.copy(grainId = index, presetName = "Custom") }
                    }
                    StudioChip("Follow", ui.followAngle) { ui = ui.copy(followAngle = !ui.followAngle, presetName = "Custom") }
                }
                LabeledSlider("Scale", ui.grainScale, 0.2f, 4f, valueText = "%.2f×".format(ui.grainScale)) { ui = ui.copy(grainScale = it, presetName = "Custom") }
                LabeledSlider("Blend", ui.grainBlend, 0f, 1f) { ui = ui.copy(grainBlend = it, presetName = "Custom") }
                PanelSection("BRUSH SLOTS")
                FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                    brushSlots.forEachIndexed { index, slot ->
                        StudioChip("${index + 1}${if (slot != null) " •" else ""}", selectedBrushSlot == index) {
                            selectedBrushSlot = index
                        }
                    }
                }
                FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                    StudioChip("Save", false) {
                        val slot = ui.brushSlot()
                        brushPrefs.edit().putString("slot_$selectedBrushSlot", slot.encode()).apply()
                        brushSlots = brushSlots.toMutableList().also { it[selectedBrushSlot] = slot }
                    }
                    if (brushSlots[selectedBrushSlot] != null) {
                        StudioChip("Load", false) { brushSlots[selectedBrushSlot]?.let { ui = ui.withBrushSlot(it) } }
                        StudioChip("Clear", false) {
                            brushPrefs.edit().remove("slot_$selectedBrushSlot").apply()
                            brushSlots = brushSlots.toMutableList().also { it[selectedBrushSlot] = null }
                        }
                    }
                }
            }
        }
        if (ui.popover == StudioPopover.Layers) {
            Popover(panelModifier(300.dp), title = "LAYERS", onClose = { ui = ui.copy(popover = null) }) {
                LayersEditor(
                    layers = layers,
                    names = names,
                    canvas = canvasView,
                    onRename = { id, name ->
                        names = names + (id to name)
                        canvasView?.editDocument { canvasView?.glRenameLayer(id, name) }
                    },
                )
            }
        }
        if (ui.popover == StudioPopover.Color) {
            Popover(panelModifier(280.dp), title = "COLOR", onClose = { ui = ui.copy(popover = null) }) {
                ColorEditor(color = ui.color, recent = ui.recentColors,
                    onPreview = { ui = ui.copy(color = it) }, onCommit = { ui = ui.withColor(it) })
            }
        }
        if (flipbookOpen) {
            LayerFlipbook(
                layers = layers, playing = flipbookPlaying, fps = flipbookFps, onionSkin = flipbookOnion, notice = notice,
                modifier = Modifier.align(Alignment.BottomCenter)
                    .padding(start = with(density) { left.toDp() }, end = with(density) { (screenW - right).toDp() },
                        bottom = with(density) { (screenH - bottom).toDp() })
                    .widthIn(max = 620.dp).fillMaxWidth(),
                onSelect = { id ->
                    stopFlipbookPlayback()
                    canvasView?.changeFlipbookLayer(id, onionSkin = flipbookOnion) { ok -> if (!ok) notice = "Canvas busy" else notice = null }
                },
                onAdd = {
                    stopFlipbookPlayback()
                    canvasView?.addFlipbookLayer { id -> notice = if (id == 0) "Layer limit or canvas busy" else null }
                },
                onPlay = {
                    if (flipbookPlaying) stopFlipbookPlayback()
                    else if (canvasView?.setFlipbookPlaying(true) == true) { notice = null; flipbookPlaying = true }
                    else notice = "Canvas busy"
                },
                onRate = {
                    stopFlipbookPlayback()
                    flipbookFps = when (flipbookFps) { 6 -> 12; 12 -> 24; else -> 6 }
                },
                onOnion = {
                    stopFlipbookPlayback()
                    val current = layers.firstOrNull { it.selected }?.id
                    if (current == null) notice = "Canvas not ready"
                    else {
                        val enabled = !flipbookOnion
                        canvasView?.changeFlipbookLayer(current, onionSkin = enabled) { ok ->
                            if (ok) { flipbookOnion = enabled; notice = null }
                            else notice = "Canvas busy"
                        }
                    }
                },
                onExportFrame = {
                    stopFlipbookPlayback()
                    val frames = flipbookFrames(layers)
                    val index = frames.indexOfFirst { it.selected }
                    if (canvasView?.canExportFlipbookFrame() != true || index < 0) notice = "Canvas busy"
                    else {
                        pendingFrameExport = frames[index].id
                        val number = (index + 1).toString().padStart(3, '0')
                        exportFlipbookFrame.launch("${project.manifest.title}-frame-$number.png")
                    }
                },
                onExportSequence = {
                    stopFlipbookPlayback()
                    val frames = flipbookFrames(layers)
                    if (canvasView?.canExportFlipbookFrame() != true || frames.isEmpty()) notice = "Canvas busy"
                    else {
                        pendingSequenceFrames = frames.map { it.id }.toIntArray()
                        exportFlipbookSequence.launch("${project.manifest.title}-frames.zip")
                    }
                },
                onClose = { closeFlipbook() },
            )
        }
        if (ui.debugOpen) {
            DebugOverlay(nativeBridge = nativeBridge, onClose = { ui = ui.copy(debugOpen = false) }, modifier = Modifier.align(Alignment.BottomStart))
        }
        if (retiring) Box(Modifier.fillMaxSize().pointerInteropFilter { true })
        if (exportingFrame) {
            Box(Modifier.fillMaxSize(), contentAlignment = Alignment.Center) {
                Box(Modifier.matchParentSize().background(Color.Black.copy(alpha = .35f)).pointerInteropFilter { true })
                Column(Modifier.clip(HivePanelShape).background(HivePanelBrush).border(1.dp, HiveLine, HivePanelShape)
                    .padding(horizontal = 22.dp, vertical = 18.dp),
                    horizontalAlignment = Alignment.CenterHorizontally, verticalArrangement = Arrangement.spacedBy(10.dp)) {
                    CircularProgressIndicator(color = HiveGold, modifier = Modifier.size(28.dp), strokeWidth = 3.dp)
                    val label = if (sequenceTotal > 0) "EXPORTING $sequenceProgress / $sequenceTotal" else "EXPORTING FRAME"
                    Text(label, color = HiveText, fontSize = 11.sp, fontWeight = FontWeight.SemiBold)
                    if (sequenceTotal > 0) TextButton(onClick = { sequenceJob?.cancel() }) { Text("Cancel", color = HiveGold) }
                }
            }
        }
    }
}

@OptIn(ExperimentalComposeUiApi::class)
@Composable
private fun Popover(modifier: Modifier, title: String, onClose: () -> Unit, content: @Composable () -> Unit) {
    Box(
        modifier = modifier
            .clip(HivePanelShape)
            .background(HivePanelBrush)
            .border(1.dp, Line, HivePanelShape),
    ) {
        Box(Modifier.matchParentSize().pointerInteropFilter { true })
        Column(modifier = Modifier.padding(horizontal = 20.dp, vertical = 10.dp)) {
            Row(modifier = Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.SpaceBetween) {
                Text(title, color = Accent, fontSize = 11.sp, letterSpacing = 1.2.sp,
                    fontWeight = FontWeight.Bold, modifier = Modifier.weight(1f))
                TextButton(onClick = onClose) { Text("Close", color = TextBright, fontSize = 12.sp) }
            }
            Box(Modifier.fillMaxWidth().height(1.dp).background(Line))
            Column(
                modifier = Modifier.verticalScroll(rememberScrollState()).padding(top = 12.dp, bottom = 4.dp),
                verticalArrangement = Arrangement.spacedBy(8.dp),
            ) { content() }
        }
    }
}

@Composable
private fun PanelSection(label: String) {
    Text(label, color = Accent, fontSize = 10.sp, letterSpacing = 1.1.sp,
        fontWeight = FontWeight.Bold, modifier = Modifier.padding(top = 8.dp))
}

@Composable
private fun StudioChip(label: String, selected: Boolean, onClick: () -> Unit) {
    Box(
        modifier = Modifier.clip(HiveCellShape)
            .background(if (selected) HiveSelected else HiveRaised)
            .border(1.dp, if (selected) Accent else Line, HiveCellShape)
            .clickable(onClick = onClick)
            .semantics { this.selected = selected }
            .defaultMinSize(minHeight = 40.dp)
            .padding(horizontal = 12.dp, vertical = 6.dp),
        contentAlignment = Alignment.Center,
    ) {
        Text(label, color = TextBright, fontSize = 12.sp, fontWeight = FontWeight.SemiBold)
    }
}

@Composable
private fun ActionRow(label: String, onClick: () -> Unit) {
    Box(modifier = Modifier.fillMaxWidth().clickable(onClick = onClick).heightIn(min = 44.dp)
        .padding(horizontal = 4.dp), contentAlignment = Alignment.CenterStart) {
        Text(label, color = TextBright, fontSize = 14.sp)
    }
}

@Composable
private fun SliderValueLabel(label: String, valueText: String) {
    Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
        Text(label, color = Muted, fontSize = 12.sp)
        Text(valueText, color = TextBright, fontSize = 12.sp, fontWeight = FontWeight.SemiBold)
    }
}

@Composable
private fun LabeledSlider(label: String, value: Float, min: Float, max: Float,
                          valueText: String = "${(value * 100).roundToInt()}%",
                          onFinished: () -> Unit = {}, onChange: (Float) -> Unit) {
    Column(modifier = Modifier.fillMaxWidth()) {
        SliderValueLabel(label, valueText)
        Slider(
            value = value.coerceIn(min, max),
            onValueChange = onChange,
            onValueChangeFinished = onFinished,
            valueRange = min..max,
            modifier = Modifier.semantics { contentDescription = label },
            colors = sliderColors(),
        )
    }
}

@Composable
private fun sliderColors() = SliderDefaults.colors(
    thumbColor = Accent,
    activeTrackColor = Accent,
    inactiveTrackColor = Color(0x33FFFFFF),
)

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun LayersEditor(
    layers: List<LayerSnapshot>,
    names: Map<Int, String>,
    canvas: LowLatencyCanvasView?,
    onRename: (Int, String) -> Unit,
) {
    val selected = layers.firstOrNull { it.selected } ?: layers.firstOrNull()
    PanelSection("LAYER STACK")
    FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
        StudioChip("Add", false) { canvas?.editDocument { canvas.glAddLayer() } }
        StudioChip("Delete", false) {
            val id = selected?.id ?: return@StudioChip
            canvas?.editDocument { canvas.glDeleteLayer(id) }
        }
        StudioChip("Duplicate", false) {
            val id = selected?.id ?: return@StudioChip
            canvas?.editDocument { canvas.glDuplicateLayer(id) }
        }
    }
    layers.forEach { layer ->
        val name = names[layer.id] ?: "Layer ${layer.id}"
        Row(
            verticalAlignment = Alignment.CenterVertically,
            modifier = Modifier.fillMaxWidth().clip(RoundedCornerShape(9.dp))
                .background(if (layer.selected) HiveSelected else HiveRaised),
        ) {
            LayerIcon(if (layer.visible) Icons.Outlined.Visibility else Icons.Outlined.VisibilityOff,
                if (layer.visible) "Hide $name" else "Show $name", if (layer.visible) Accent else Muted) {
                canvas?.editDocument { canvas.glSetLayerVisible(layer.id, !layer.visible) }
            }
            Box(Modifier.weight(1f).heightIn(min = 40.dp).clickable {
                canvas?.editDocument { canvas.glSelectLayer(layer.id) }
            }.semantics { this.selected = layer.selected }, contentAlignment = Alignment.CenterStart) {
                Text(name, color = if (layer.selected) TextBright else Muted, fontSize = 13.sp, maxLines = 2)
            }
            LayerIcon(Icons.Outlined.KeyboardArrowUp, "Move $name up", Muted) {
                canvas?.editDocument { canvas.glMoveLayer(layer.id, 1) }
            }
            LayerIcon(Icons.Outlined.KeyboardArrowDown, "Move $name down", Muted) {
                canvas?.editDocument { canvas.glMoveLayer(layer.id, -1) }
            }
        }
    }
    if (selected != null) {
        PanelSection("SELECTED LAYER")
        var draft by remember(selected.id) { mutableStateOf(names[selected.id] ?: "") }
        Text("Name", color = Muted, fontSize = 12.sp)
        BasicTextField(
            value = draft,
            onValueChange = {
                draft = it.take(48)
                onRename(selected.id, draft.ifBlank { "Layer ${selected.id}" })
            },
            textStyle = TextStyle(color = TextBright, fontSize = 14.sp),
            cursorBrush = SolidColor(Accent),
            singleLine = true,
            modifier = Modifier.fillMaxWidth().semantics { contentDescription = "Layer name" }
                .border(1.dp, Line, RoundedCornerShape(8.dp)).padding(10.dp),
        )
        LabeledSlider("Opacity", selected.opacity, 0f, 1f) { value ->
            canvas?.editDocument { canvas.glSetLayerOpacity(selected.id, value) }
        }
        FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
            StudioChip("Alpha lock", selected.alphaLock) {
                canvas?.editDocument { canvas.glSetLayerAlphaLock(selected.id, !selected.alphaLock) }
            }
            StudioChip("Clipping", selected.clippingMask) {
                canvas?.editDocument { canvas.glSetLayerClipping(selected.id, !selected.clippingMask) }
            }
        }
        var blendOpen by remember { mutableStateOf(false) }
        Text("Blend mode", color = Muted, fontSize = 12.sp)
        Box {
            StudioChip("${NativeRendererBridge.BLEND_MODE_NAMES.getOrElse(selected.blendMode) { "Normal" }} ▾", false) {
                blendOpen = true
            }
            DropdownMenu(expanded = blendOpen, onDismissRequest = { blendOpen = false }) {
                NativeRendererBridge.BLEND_MODE_NAMES.forEachIndexed { index, label ->
                    DropdownMenuItem(text = { Text(if (selected.blendMode == index) "✓  $label" else label) }, onClick = {
                        blendOpen = false
                        canvas?.editDocument { canvas.glSetLayerBlendMode(selected.id, index) }
                    })
                }
            }
        }
    }
}

@Composable
private fun LayerIcon(icon: ImageVector, label: String, tint: Color, onClick: () -> Unit) {
    Box(Modifier.size(40.dp).clip(CircleShape).clickable(onClick = onClick), contentAlignment = Alignment.Center) {
        Icon(icon, contentDescription = label, tint = tint, modifier = Modifier.size(20.dp))
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun ColorEditor(color: Color, recent: List<Color>, onPreview: (Color) -> Unit, onCommit: (Color) -> Unit) {
    val initial = remember { FloatArray(3).also { android.graphics.Color.colorToHSV(color.toArgb(), it) } }
    var hue by remember { mutableFloatStateOf(initial[0]) }
    var sat by remember { mutableFloatStateOf(initial[1]) }
    var value by remember { mutableFloatStateOf(initial[2]) }
    val preview by rememberUpdatedState(onPreview)
    val commit by rememberUpdatedState(onCommit)
    fun currentColor() = Color.hsv(hue, sat, value)
    fun previewCurrent() = preview(currentColor())
    fun commitCurrent() = commit(currentColor())
    LaunchedEffect(color) {
        if (color.toArgb() != currentColor().toArgb()) {
            val hsv = FloatArray(3).also { android.graphics.Color.colorToHSV(color.toArgb(), it) }
            if (hsv[1] > 0f && hsv[2] > 0f) hue = hsv[0]
            sat = hsv[1]
            value = hsv[2]
        }
    }
    val hueColor = Color.hsv(hue, 1f, 1f)
    val radians = Math.toRadians(hue.toDouble())
    PanelSection("HUE")
    Box(
        modifier = Modifier.size(168.dp)
            .pointerInput(Unit) {
                detectTapGestures { point ->
                    hue = hueFromPoint(point.x, point.y, size.width.toFloat(), size.height.toFloat())
                    previewCurrent(); commitCurrent()
                }
            }
            .pointerInput(Unit) {
                fun update(point: Offset) {
                    hue = hueFromPoint(point.x, point.y, size.width.toFloat(), size.height.toFloat())
                    previewCurrent()
                }
                detectDragGestures(onDragStart = { update(it) }, onDragEnd = { commitCurrent() }) { change, _ ->
                    update(change.position); change.consume()
                }
            },
    ) {
        Canvas(Modifier.fillMaxSize()) {
            drawCircle(brush = Brush.sweepGradient(listOf(
                Color.Red, Color.Yellow, Color.Green, Color.Cyan, Color.Blue, Color.Magenta, Color.Red,
            )))
            drawCircle(Color(0xFF252720), radius = size.minDimension * 0.34f)
            drawCircle(color, radius = size.minDimension * 0.20f)
            drawCircle(TextBright, radius = size.minDimension * 0.20f, style = Stroke(1.dp.toPx()))
            val marker = Offset(center.x + cos(radians).toFloat() * size.minDimension * 0.42f,
                center.y + sin(radians).toFloat() * size.minDimension * 0.42f)
            drawCircle(Color.Black, radius = 6.dp.toPx(), center = marker)
            drawCircle(Color.White, radius = 4.dp.toPx(), center = marker, style = Stroke(2.dp.toPx()))
        }
    }
    PanelSection("SATURATION / BRIGHTNESS")
    Box(
        modifier = Modifier.fillMaxWidth().height(110.dp)
            .pointerInput(Unit) {
                detectTapGestures { point ->
                    val sv = saturationValueFromPoint(point.x, point.y, size.width.toFloat(), size.height.toFloat())
                    sat = sv.first; value = sv.second
                    previewCurrent(); commitCurrent()
                }
            }
            .pointerInput(Unit) {
                fun update(point: Offset) {
                    val sv = saturationValueFromPoint(point.x, point.y, size.width.toFloat(), size.height.toFloat())
                    sat = sv.first; value = sv.second
                    previewCurrent()
                }
                detectDragGestures(onDragStart = { update(it) }, onDragEnd = { commitCurrent() }) { change, _ ->
                    update(change.position); change.consume()
                }
            }
            .background(Brush.horizontalGradient(listOf(Color.White, hueColor)))
            .background(Brush.verticalGradient(listOf(Color.Transparent, Color.Black))),
    ) {
        Canvas(Modifier.fillMaxSize()) {
            val marker = Offset((sat * size.width).coerceIn(0f, size.width), ((1f - value) * size.height).coerceIn(0f, size.height))
            drawCircle(Color.Black, radius = 6.dp.toPx(), center = marker, style = Stroke(3.dp.toPx()))
            drawCircle(Color.White, radius = 5.dp.toPx(), center = marker, style = Stroke(2.dp.toPx()))
        }
    }
    Text("#%06X".format(color.toArgb() and 0xFFFFFF), color = TextBright, fontSize = 13.sp, fontWeight = FontWeight.SemiBold)
    LabeledSlider("Hue", hue, 0f, 360f, valueText = "${hue.roundToInt()}°", onFinished = { commitCurrent() }) {
        hue = it; previewCurrent()
    }
    LabeledSlider("Saturation", sat, 0f, 1f, onFinished = { commitCurrent() }) { sat = it; previewCurrent() }
    LabeledSlider("Brightness", value, 0f, 1f, onFinished = { commitCurrent() }) { value = it; previewCurrent() }
    PanelSection("RECENT")
    FlowRow(horizontalArrangement = Arrangement.spacedBy(2.dp), verticalArrangement = Arrangement.spacedBy(2.dp)) {
        recent.forEach { swatch ->
            Box(modifier = Modifier.size(40.dp).clip(CircleShape)
                .clickable { onCommit(swatch) }
                .semantics { contentDescription = "Color #%06X".format(swatch.toArgb() and 0xFFFFFF) },
                contentAlignment = Alignment.Center) {
                Box(Modifier.size(28.dp).clip(CircleShape).background(swatch)
                    .border(if (swatch == color) 2.dp else 1.dp, if (swatch == color) Accent else TextBright, CircleShape))
            }
        }
    }
}

private fun toggle(current: StudioPopover?, next: StudioPopover): StudioPopover? {
    return if (current == next) null else next
}

private fun encodeThumbnail(bridge: NativeRendererBridge): ByteArray? {
    val argb = bridge.renderPreview(512) ?: return null
    if (argb.size != 512 * 512) return null
    val bitmap = Bitmap.createBitmap(512, 512, Bitmap.Config.ARGB_8888)
    bitmap.setPixels(argb, 0, 512, 0, 0, 512, 512)
    val stream = ByteArrayOutputStream()
    val format = if (Build.VERSION.SDK_INT >= 30) {
        Bitmap.CompressFormat.WEBP_LOSSY
    } else {
        @Suppress("DEPRECATION")
        Bitmap.CompressFormat.WEBP
    }
    bitmap.compress(format, 82, stream)
    bitmap.recycle()
    return stream.toByteArray()
}

private suspend fun writeFlipbookFramePng(
    context: android.content.Context, bridge: NativeRendererBridge, directory: String, frameId: Int, uri: Uri,
): Boolean = withContext(Dispatchers.IO) {
    runCatching {
        val cache = File.createTempFile("kravation-frame-", ".png", context.cacheDir)
        try {
            if (!bridge.exportFlipbookFramePng(frameId, directory, cache.absolutePath)) false
            else context.contentResolver.openOutputStream(uri, "wt")?.use { out ->
                cache.inputStream().use { it.copyTo(out) }
                true
            } ?: false
        } finally {
            cache.delete()
        }
    }.getOrDefault(false)
}

private suspend fun writeFlipbookSequenceZip(
    context: android.content.Context, bridge: NativeRendererBridge, directory: String,
    ids: IntArray, uri: Uri, onProgress: (Int) -> Unit,
): Boolean = withContext(Dispatchers.IO) {
    var archive: File? = null
    var frame: File? = null
    try {
        val archiveFile = File.createTempFile("kravation-sequence-", ".zip", context.cacheDir)
        archive = archiveFile
        val frameFile = File.createTempFile("kravation-sequence-frame-", ".png", context.cacheDir)
        frame = frameFile
        val generation = bridge.prepareFlipbookSequence(directory, ids)
        if (generation < 0) return@withContext false
        val built = buildFlipbookSequenceZip(archiveFile, frameFile, ids,
            renderFrame = { id, file -> bridge.exportFlipbookSequenceFrame(directory, ids, generation, id, file.absolutePath) },
            validateSnapshot = { bridge.checkFlipbookSequence(directory, ids, generation) },
            onProgress = { count -> withContext(Dispatchers.Main) { onProgress(count) } },
        )
        if (!built) return@withContext false
        currentCoroutineContext().ensureActive()
        context.contentResolver.openOutputStream(uri, "wt")?.use { output ->
            archiveFile.inputStream().buffered().use { input ->
                val buffer = ByteArray(128 * 1024)
                while (true) {
                    currentCoroutineContext().ensureActive()
                    val count = input.read(buffer)
                    if (count < 0) break
                    output.write(buffer, 0, count)
                }
            }
            true
        } ?: false
    } catch (cancelled: CancellationException) {
        throw cancelled
    } catch (_: Exception) {
        false
    } finally {
        archive?.delete()
        frame?.delete()
    }
}

private suspend fun writePng(context: android.content.Context, bridge: NativeRendererBridge, uri: Uri): Boolean {
    return withContext(Dispatchers.IO) {
        val cache = File(context.cacheDir, "export.png")
        val exported = bridge.exportPng(cache.absolutePath)
        if (!exported) return@withContext false
        val copied = context.contentResolver.openOutputStream(uri)?.use { out ->
            cache.inputStream().use { it.copyTo(out) }
            true
        } ?: false
        cache.delete()
        copied
    }
}
