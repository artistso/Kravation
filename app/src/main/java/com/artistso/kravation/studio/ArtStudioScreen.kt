package com.artistso.kravation.studio

import android.graphics.Bitmap
import android.net.Uri
import android.os.Build
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Slider
import androidx.compose.material3.SliderDefaults
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.ExperimentalComposeUiApi
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.graphics.toArgb
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.input.pointer.pointerInteropFilter
import androidx.compose.ui.platform.LocalContext
import androidx.lifecycle.compose.LocalLifecycleOwner
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.LifecycleEventObserver
import com.artistso.kravation.bridge.LayerSnapshot
import com.artistso.kravation.bridge.NativeRendererBridge
import com.artistso.kravation.debug.DebugOverlay
import com.artistso.kravation.gallery.GalleryProject
import com.artistso.kravation.input.LowLatencyCanvasView
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.ByteArrayOutputStream
import java.io.File
import kotlin.math.atan2
import kotlin.math.pow
import kotlin.math.roundToInt

private val Glass = Color(0xEB1A1C22)
private val Line = Color(0x26FFFFFF)
private val Accent = Color(0xFF4C9AFF)
private val Muted = Color(0xFFC5CDD8)

@OptIn(ExperimentalComposeUiApi::class)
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
    var filterArmed by remember { mutableStateOf(false) }
    var liquifyArmed by remember { mutableStateOf(false) }

    val exportDoc = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/octet-stream")) { uri ->
        if (uri == null) return@rememberLauncherForActivityResult
        scope.launch {
            val webp = encodeThumbnail(nativeBridge)
            nativeBridge.flushPendingSaves(webp)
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

    fun selectTool(next: StudioTool) {
        val prev = ui.tool
        if (prev == StudioTool.Liquify && next != StudioTool.Liquify && liquifyArmed) {
            liquifyArmed = false
            canvasView?.runGl { nativeBridge.cancelLiquify() }
        }
        if (next == StudioTool.Liquify && prev != StudioTool.Liquify) {
            liquifyArmed = true
            canvasView?.runGl { nativeBridge.beginLiquify() }
        }
        val popover = when {
            next == StudioTool.Liquify -> StudioPopover.Liquify
            ui.popover == StudioPopover.Liquify -> null
            else -> ui.popover
        }
        ui = ui.copy(tool = next, popover = popover)
    }

    fun closeFilters(cancel: Boolean) {
        if (cancel && filterArmed) canvasView?.runGl { nativeBridge.cancelFilter() }
        filterArmed = false
        ui = ui.copy(popover = null)
    }

    fun openFilters() {
        if (ui.popover == StudioPopover.Filters) {
            closeFilters(cancel = true)
            return
        }
        filterArmed = true
        canvasView?.runGl { nativeBridge.beginFilter() }
        ui = ui.copy(popover = StudioPopover.Filters)
    }

    fun previewFilter(next: CanvasUiState) {
        ui = next
        val kind = when (next.filterKind) {
            FilterKind.Hsb -> 0
            FilterKind.Blur -> 1
            FilterKind.Halftone -> 2
            FilterKind.Chroma -> 3
        }
        canvasView?.runGl {
            nativeBridge.previewFilter(
                kind,
                next.hue,
                next.saturation,
                next.brightness,
                next.curveShadows,
                next.curveMids,
                next.curveHighlights,
                next.blurRadius,
                next.halftoneCell,
                next.chromaPx,
            )
        }
    }

    fun leave() {
        val webp = encodeThumbnail(nativeBridge)
        canvasView?.retireDocument(webp) ?: nativeBridge.retireDocument(webp)
        onClose()
    }

    DisposableEffect(lifecycleOwner) {
        val observer = LifecycleEventObserver { _, event ->
            if (event == Lifecycle.Event.ON_PAUSE) {
                val webp = encodeThumbnail(nativeBridge)
                nativeBridge.flushPendingSaves(webp)
            }
        }
        lifecycleOwner.lifecycle.addObserver(observer)
        onDispose { lifecycleOwner.lifecycle.removeObserver(observer) }
    }

    LaunchedEffect(
        ui.tool, ui.sizePx, ui.opacity, ui.spacing, ui.hardness, ui.pressure, ui.color, ui.presetName,
        ui.quickShape, ui.guide, ui.assisted, ui.fillThreshold,
    ) {
        val preset = CanvasUiState.presets.firstOrNull { it.name == ui.presetName } ?: CanvasUiState.presets.first()
        val curves = FloatArray(8)
        val response = ui.pressure.coerceIn(0f, 1f)
        val sizeCurve = floatArrayOf(1f - response * 0.8f, 0.45f, 0.78f, 1f)
        val alphaCurve = floatArrayOf(0.25f + (1f - response) * 0.45f, 0.62f, 0.86f, 1f)
        sizeCurve.copyInto(curves, 0)
        alphaCurve.copyInto(curves, 4)
        nativeBridge.applyBrushPreset(
            baseRadiusPx = ui.sizePx,
            spacingRatio = ui.spacing,
            grainScale = preset.grainScale,
            grainTexturized = ui.hardness < 0.97f,
            followStrokeAngle = preset.followAngle,
            pressureCurves = curves,
            grainContrast = (1f - ui.hardness) * 1.7f,
            grainBlend = preset.grainBlend,
            shapeId = preset.shapeId,
            grainId = preset.grainId,
            srgbR = ui.color.red,
            srgbG = ui.color.green,
            srgbB = ui.color.blue,
            opacity = ui.opacity,
        )
        canvasView?.setEraser(ui.tool == StudioTool.Eraser)
        canvasView?.inputMode = when (ui.tool) {
            StudioTool.Lasso -> 2
            StudioTool.RectSelect -> 3
            StudioTool.Fill -> 4
            StudioTool.Liquify -> 5
            StudioTool.Brush, StudioTool.Eraser -> 0
        }
        canvasView?.quickShapeEnabled = ui.quickShape
        canvasView?.fillThreshold = ui.fillThreshold
        nativeBridge.setGuide(ui.guide.ordinal, ui.assisted)
    }

    Box(modifier = Modifier.fillMaxSize().background(Color(0xFF101114))) {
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
                view.onColorSampled = { argb ->
                    ui = ui.copy(eyedropperArmed = false).withColor(Color(argb))
                }
                view.onHistoryChanged = { undo, redo ->
                    undoCount = undo
                    redoCount = redo
                }
                view.onLassoFinished = { points ->
                    val op = ui.selectionOp.ordinal
                    view.runGl { nativeBridge.selectPolygon(points, op) }
                    view.setSelectionAnimating(true)
                }
                view.onRectFinished = { x0, y0, x1, y1 ->
                    val op = ui.selectionOp.ordinal
                    view.runGl { nativeBridge.selectRect(x0, y0, x1, y1, op) }
                    view.setSelectionAnimating(true)
                }
                view.onFillDown = { x, y ->
                    val color = ui.color
                    val threshold = ui.fillThreshold
                    view.runGl {
                        nativeBridge.beginFill(
                            x, y,
                            linearChannel(color.red),
                            linearChannel(color.green),
                            linearChannel(color.blue),
                            color.alpha * ui.opacity,
                            threshold,
                        )
                    }
                }
                view.onFillThreshold = { threshold ->
                    ui = ui.copy(fillThreshold = threshold)
                    view.runGl { nativeBridge.previewFill(threshold) }
                }
                view.onFillUp = {
                    view.runGl { nativeBridge.commitFill() }
                }
                view.onPhase5Cancel = {
                    if (ui.tool == StudioTool.Fill) view.runGl { nativeBridge.cancelFill() }
                }
                view.onLiquifyDrag = { x, y, dx, dy ->
                    val mode = ui.liquifyMode.ordinal
                    val radius = ui.liquifyRadius
                    val strength = ui.liquifyStrength
                    view.runGl { nativeBridge.dragLiquify(mode, x, y, dx, dy, radius, strength) }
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

        GlassColumn(
            modifier = Modifier
                .align(Alignment.CenterStart)
                .padding(start = 12.dp, top = 108.dp, bottom = 16.dp)
                .width(108.dp)
                .fillMaxHeight(),
            fillHeight = true,
        ) {
            Row(Modifier.weight(1f).fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                VerticalMeter(
                    label = "Size",
                    valueText = "${ui.sizePx.roundToInt()}",
                    fraction = CanvasUiState.sizeToSlider(ui.sizePx),
                    onFraction = { ui = ui.copy(sizePx = CanvasUiState.sliderToSize(it)) },
                    modifier = Modifier.weight(1f).fillMaxHeight(),
                )
                VerticalMeter(
                    label = "Op",
                    valueText = "${(ui.opacity * 100).roundToInt()}",
                    fraction = ((ui.opacity - 0.02f) / 0.98f).coerceIn(0f, 1f),
                    onFraction = { ui = ui.copy(opacity = 0.02f + it.coerceIn(0f, 1f) * 0.98f) },
                    modifier = Modifier.weight(1f).fillMaxHeight(),
                )
            }
            StudioChip("Pick", ui.eyedropperArmed) { ui = ui.copy(eyedropperArmed = !ui.eyedropperArmed) }
            StudioChip("Undo", undoCount > 0) { canvasView?.requestUndo() }
            StudioChip("Redo", redoCount > 0) { canvasView?.requestRedo() }
        }

        GlassColumn(
            modifier = Modifier
                .align(Alignment.TopCenter)
                .padding(top = 12.dp)
                .fillMaxWidth()
                .padding(horizontal = 112.dp),
        ) {
            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp), modifier = Modifier.fillMaxWidth().padding(bottom = 4.dp)) {
                StudioChip("Lasso", ui.tool == StudioTool.Lasso) { selectTool(StudioTool.Lasso) }
                StudioChip("Rect", ui.tool == StudioTool.RectSelect) { selectTool(StudioTool.RectSelect) }
                StudioChip("Fill", ui.tool == StudioTool.Fill) { selectTool(StudioTool.Fill) }
                StudioChip("Warp", ui.tool == StudioTool.Liquify) { selectTool(StudioTool.Liquify) }
                StudioChip("FX", ui.popover == StudioPopover.Filters) { openFilters() }
                StudioChip("Guide", ui.popover == StudioPopover.Guides || ui.guide != GuideKind.Off) {
                    ui = ui.copy(popover = toggle(ui.popover, StudioPopover.Guides))
                }
                StudioChip("Sel", ui.popover == StudioPopover.Select) {
                    ui = ui.copy(popover = toggle(ui.popover, StudioPopover.Select))
                }
            }
            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.SpaceBetween, modifier = Modifier.fillMaxWidth()) {
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalAlignment = Alignment.CenterVertically) {
                    StudioChip("Gallery", false) { leave() }
                    StudioChip("Actions", ui.popover == StudioPopover.Actions) {
                        ui = ui.copy(popover = toggle(ui.popover, StudioPopover.Actions))
                    }
                    if (notice != null) Text(notice ?: "", color = Accent, fontSize = 12.sp)
                }
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    StudioChip("Brush", ui.tool == StudioTool.Brush) { selectTool(StudioTool.Brush) }
                    StudioChip("Eraser", ui.tool == StudioTool.Eraser) { selectTool(StudioTool.Eraser) }
                    StudioChip("Studio", ui.popover == StudioPopover.Brush) {
                        ui = ui.copy(popover = toggle(ui.popover, StudioPopover.Brush))
                    }
                    StudioChip("Layers", ui.popover == StudioPopover.Layers) {
                        ui = ui.copy(popover = toggle(ui.popover, StudioPopover.Layers))
                    }
                    Box(
                        modifier = Modifier
                            .size(28.dp)
                            .clip(CircleShape)
                            .background(ui.color)
                            .border(1.dp, Color.White, CircleShape)
                            .clickable { ui = ui.copy(popover = toggle(ui.popover, StudioPopover.Color)) },
                    )
                    StudioChip("DBG", ui.debugOpen) { ui = ui.copy(debugOpen = !ui.debugOpen) }
                }
            }
        }

        if (ui.popover == StudioPopover.Actions) {
            Popover(Modifier.align(Alignment.TopStart).padding(start = 112.dp, top = 78.dp).width(240.dp)) {
                ActionRow("Export .artdoc") {
                    ui = ui.copy(popover = null)
                    exportDoc.launch("${project.manifest.title}.artdoc")
                }
                ActionRow("Export PNG") {
                    ui = ui.copy(popover = null)
                    exportPng.launch("${project.manifest.title}.png")
                }
                ActionRow("Fit to Screen") { canvasView?.fitToScreen() }
                Text(
                    "${project.manifest.width}×${project.manifest.height}  ${project.manifest.dpi.toInt()} dpi\n${project.manifest.colorProfile.wire}  ${layers.size} layers",
                    color = Muted,
                    fontSize = 12.sp,
                    modifier = Modifier.padding(top = 8.dp),
                )
            }
        }
        if (ui.popover == StudioPopover.Brush) {
            Popover(Modifier.align(Alignment.TopEnd).padding(end = 16.dp, top = 78.dp).width(280.dp)) {
                CanvasUiState.presets.forEach { preset ->
                    StudioChip(preset.name, ui.presetName == preset.name) {
                        ui = ui.copy(
                            presetName = preset.name,
                            spacing = preset.spacing,
                            hardness = preset.hardness,
                            tool = StudioTool.Brush,
                        )
                    }
                }
                LabeledSlider("Spacing", ui.spacing, 0.02f, 0.4f) { ui = ui.copy(spacing = it) }
                LabeledSlider("Hardness", ui.hardness, 0f, 1f) { ui = ui.copy(hardness = it) }
                LabeledSlider("Pressure", ui.pressure, 0f, 1f) { ui = ui.copy(pressure = it) }
            }
        }
        if (ui.popover == StudioPopover.Layers) {
            Popover(Modifier.align(Alignment.TopEnd).padding(end = 16.dp, top = 78.dp).width(300.dp).fillMaxHeight(0.72f)) {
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
        if (ui.popover == StudioPopover.Select) {
            Popover(Modifier.align(Alignment.TopStart).padding(start = 128.dp, top = 112.dp).width(240.dp)) {
                Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    StudioChip("New", ui.selectionOp == SelectionOp.Replace) { ui = ui.copy(selectionOp = SelectionOp.Replace) }
                    StudioChip("Add", ui.selectionOp == SelectionOp.Add) { ui = ui.copy(selectionOp = SelectionOp.Add) }
                    StudioChip("Sub", ui.selectionOp == SelectionOp.Subtract) { ui = ui.copy(selectionOp = SelectionOp.Subtract) }
                }
                ActionRow("Invert") {
                    canvasView?.runGl { nativeBridge.invertSelection() }
                    canvasView?.setSelectionAnimating(true)
                }
                ActionRow("Clear") {
                    canvasView?.runGl { nativeBridge.clearSelection() }
                    canvasView?.setSelectionAnimating(false)
                }
            }
        }
        if (ui.popover == StudioPopover.Liquify) {
            Popover(Modifier.align(Alignment.TopEnd).padding(end = 16.dp, top = 112.dp).width(260.dp)) {
                LiquifyMode.entries.forEach { mode ->
                    StudioChip(liquifyLabel(mode), ui.liquifyMode == mode) { ui = ui.copy(liquifyMode = mode) }
                }
                LabeledSlider("Radius", ui.liquifyRadius, 8f, 400f) { ui = ui.copy(liquifyRadius = it) }
                LabeledSlider("Strength", ui.liquifyStrength, 0.02f, 1f) { ui = ui.copy(liquifyStrength = it) }
                Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    StudioChip("Apply", false) {
                        liquifyArmed = false
                        canvasView?.runGl { nativeBridge.applyLiquify() }
                        ui = ui.copy(tool = StudioTool.Brush, popover = null)
                    }
                    StudioChip("Reset", false) { canvasView?.runGl { nativeBridge.resetLiquify() } }
                    StudioChip("Cancel", false) {
                        liquifyArmed = false
                        canvasView?.runGl { nativeBridge.cancelLiquify() }
                        ui = ui.copy(tool = StudioTool.Brush, popover = null)
                    }
                }
            }
        }
        if (ui.popover == StudioPopover.Filters) {
            Popover(Modifier.align(Alignment.TopEnd).padding(end = 16.dp, top = 112.dp).width(280.dp)) {
                Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    StudioChip("HSB", ui.filterKind == FilterKind.Hsb) { ui = ui.copy(filterKind = FilterKind.Hsb) }
                    StudioChip("Blur", ui.filterKind == FilterKind.Blur) { ui = ui.copy(filterKind = FilterKind.Blur) }
                    StudioChip("Dot", ui.filterKind == FilterKind.Halftone) { ui = ui.copy(filterKind = FilterKind.Halftone) }
                    StudioChip("RGB", ui.filterKind == FilterKind.Chroma) { ui = ui.copy(filterKind = FilterKind.Chroma) }
                }
                when (ui.filterKind) {
                    FilterKind.Hsb -> {
                        LabeledSlider("Hue", ui.hue, -180f, 180f) { previewFilter(ui.copy(hue = it)) }
                        LabeledSlider("Sat", ui.saturation, -1f, 1f) { previewFilter(ui.copy(saturation = it)) }
                        LabeledSlider("Bright", ui.brightness, -1f, 1f) { previewFilter(ui.copy(brightness = it)) }
                        LabeledSlider("Shadow", ui.curveShadows, -0.5f, 0.5f) { previewFilter(ui.copy(curveShadows = it)) }
                        LabeledSlider("Mid", ui.curveMids, -0.5f, 0.5f) { previewFilter(ui.copy(curveMids = it)) }
                        LabeledSlider("High", ui.curveHighlights, -0.5f, 0.5f) { previewFilter(ui.copy(curveHighlights = it)) }
                    }
                    FilterKind.Blur -> LabeledSlider("Radius", ui.blurRadius, 0f, 32f) { previewFilter(ui.copy(blurRadius = it)) }
                    FilterKind.Halftone -> LabeledSlider("Cell", ui.halftoneCell, 3f, 24f) { previewFilter(ui.copy(halftoneCell = it)) }
                    FilterKind.Chroma -> LabeledSlider("Split", ui.chromaPx, 0f, 16f) { previewFilter(ui.copy(chromaPx = it)) }
                }
                Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    StudioChip("Apply", false) {
                        filterArmed = false
                        canvasView?.runGl { nativeBridge.applyFilter() }
                        ui = ui.copy(popover = null)
                    }
                    StudioChip("Cancel", false) { closeFilters(cancel = true) }
                }
            }
        }
        if (ui.popover == StudioPopover.Guides) {
            Popover(Modifier.align(Alignment.TopCenter).padding(top = 112.dp).width(280.dp)) {
                StudioChip("QuickShape", ui.quickShape) { ui = ui.copy(quickShape = !ui.quickShape) }
                Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    StudioChip("1 pt", ui.guide == GuideKind.OnePoint) { ui = ui.copy(guide = GuideKind.OnePoint) }
                    StudioChip("2 pt", ui.guide == GuideKind.TwoPoint) { ui = ui.copy(guide = GuideKind.TwoPoint) }
                    StudioChip("3 pt", ui.guide == GuideKind.ThreePoint) { ui = ui.copy(guide = GuideKind.ThreePoint) }
                    StudioChip("Ortho", ui.guide == GuideKind.Orthographic) { ui = ui.copy(guide = GuideKind.Orthographic) }
                }
                StudioChip("Off", ui.guide == GuideKind.Off) { ui = ui.copy(guide = GuideKind.Off, assisted = false) }
                StudioChip("Assisted", ui.assisted) {
                    ui = ui.copy(assisted = !ui.assisted, guide = if (!ui.assisted && ui.guide == GuideKind.Off) GuideKind.OnePoint else ui.guide)
                }
            }
        }
        if (ui.popover == StudioPopover.Color) {
            Popover(Modifier.align(Alignment.TopEnd).padding(end = 16.dp, top = 78.dp).width(280.dp)) {
                ColorEditor(color = ui.color, recent = ui.recentColors) { ui = ui.withColor(it) }
            }
        }
        if (ui.debugOpen) {
            DebugOverlay(nativeBridge = nativeBridge, modifier = Modifier.align(Alignment.BottomStart))
        }
    }
}

@OptIn(ExperimentalComposeUiApi::class)
@Composable
private fun GlassColumn(modifier: Modifier, fillHeight: Boolean = false, content: @Composable androidx.compose.foundation.layout.ColumnScope.() -> Unit) {
    Box(
        modifier = modifier
            .clip(RoundedCornerShape(18.dp))
            .background(Glass)
            .border(1.dp, Line, RoundedCornerShape(18.dp)),
    ) {
        Box(Modifier.matchParentSize().pointerInteropFilter { true })
        Column(
            modifier = Modifier.padding(10.dp).then(if (fillHeight) Modifier.fillMaxHeight() else Modifier),
            verticalArrangement = Arrangement.spacedBy(6.dp),
        ) { content() }
    }
}

@OptIn(ExperimentalComposeUiApi::class)
@Composable
private fun Popover(modifier: Modifier, content: @Composable () -> Unit) {
    Box(
        modifier = modifier
            .clip(RoundedCornerShape(16.dp))
            .background(Glass)
            .border(1.dp, Line, RoundedCornerShape(16.dp)),
    ) {
        Box(Modifier.matchParentSize().pointerInteropFilter { true })
        Column(
            modifier = Modifier.padding(12.dp).verticalScroll(rememberScrollState()),
            verticalArrangement = Arrangement.spacedBy(8.dp),
        ) { content() }
    }
}

@Composable
private fun StudioChip(label: String, selected: Boolean, onClick: () -> Unit) {
    Text(
        text = label,
        color = Color.White,
        fontSize = 12.sp,
        fontWeight = FontWeight.SemiBold,
        modifier = Modifier
            .clip(RoundedCornerShape(9.dp))
            .background(if (selected) Accent else Color(0x18FFFFFF))
            .clickable(onClick = onClick)
            .padding(horizontal = 8.dp, vertical = 6.dp),
    )
}

@Composable
private fun ActionRow(label: String, onClick: () -> Unit) {
    Text(
        label,
        color = Color.White,
        fontSize = 14.sp,
        modifier = Modifier.fillMaxWidth().clickable(onClick = onClick).padding(vertical = 6.dp),
    )
}

@Composable
private fun LabeledSlider(label: String, value: Float, min: Float, max: Float, onChange: (Float) -> Unit) {
    Text(label, color = Muted, fontSize = 11.sp)
    Slider(
        value = value.coerceIn(min, max),
        onValueChange = onChange,
        valueRange = min..max,
        colors = sliderColors(),
    )
}

@Composable
private fun sliderColors() = SliderDefaults.colors(
    thumbColor = Accent,
    activeTrackColor = Accent,
    inactiveTrackColor = Color(0x33FFFFFF),
)

@Composable
private fun LayersEditor(
    layers: List<LayerSnapshot>,
    names: Map<Int, String>,
    canvas: LowLatencyCanvasView?,
    onRename: (Int, String) -> Unit,
) {
    val selected = layers.firstOrNull { it.selected } ?: layers.firstOrNull()
    Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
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
        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
            Text(if (layer.visible) "●" else "○", color = if (layer.visible) Accent else Muted, modifier = Modifier.clickable {
                canvas?.editDocument { canvas.glSetLayerVisible(layer.id, !layer.visible) }
            })
            Text(
                name,
                color = if (layer.selected) Color.White else Muted,
                fontSize = 13.sp,
                modifier = Modifier.weight(1f).clickable {
                    canvas?.editDocument { canvas.glSelectLayer(layer.id) }
                },
            )
            Text("↑", color = Muted, modifier = Modifier.clickable {
                canvas?.editDocument { canvas.glMoveLayer(layer.id, 1) }
            })
            Text("↓", color = Muted, modifier = Modifier.clickable {
                canvas?.editDocument { canvas.glMoveLayer(layer.id, -1) }
            })
        }
    }
    if (selected != null) {
        var draft by remember(selected.id) { mutableStateOf(names[selected.id] ?: "") }
        BasicTextField(
            value = draft,
            onValueChange = {
                draft = it.take(48)
                onRename(selected.id, draft.ifBlank { "Layer ${selected.id}" })
            },
            textStyle = TextStyle(color = Color.White, fontSize = 14.sp),
            cursorBrush = SolidColor(Accent),
            singleLine = true,
            modifier = Modifier.fillMaxWidth().border(1.dp, Line, RoundedCornerShape(8.dp)).padding(8.dp),
        )
        LabeledSlider("Opacity", selected.opacity, 0f, 1f) { value ->
            canvas?.editDocument { canvas.glSetLayerOpacity(selected.id, value) }
        }
        Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
            StudioChip(if (selected.alphaLock) "Alpha Lock" else "Alpha", selected.alphaLock) {
                canvas?.editDocument { canvas.glSetLayerAlphaLock(selected.id, !selected.alphaLock) }
            }
            StudioChip(if (selected.clippingMask) "Clip" else "Clip Off", selected.clippingMask) {
                canvas?.editDocument { canvas.glSetLayerClipping(selected.id, !selected.clippingMask) }
            }
        }
        NativeRendererBridge.BLEND_MODE_NAMES.forEachIndexed { index, label ->
            StudioChip(label, selected.blendMode == index) {
                canvas?.editDocument { canvas.glSetLayerBlendMode(selected.id, index) }
            }
        }
    }
}

@Composable
private fun ColorEditor(color: Color, recent: List<Color>, onColor: (Color) -> Unit) {
    val hsv = remember(color) {
        FloatArray(3).also { android.graphics.Color.colorToHSV(color.toArgb(), it) }
    }
    var hue by remember(color) { mutableFloatStateOf(hsv[0]) }
    var sat by remember(color) { mutableFloatStateOf(hsv[1]) }
    var value by remember(color) { mutableFloatStateOf(hsv[2]) }
    val hueColor = Color.hsv(hue, 1f, 1f)
    Box(
        modifier = Modifier
            .size(168.dp)
            .pointerInput(Unit) {
                detectDragGestures { change, _ ->
                    val cx = size.width / 2f
                    val cy = size.height / 2f
                    val angle = atan2(change.position.y - cy, change.position.x - cx)
                    hue = ((Math.toDegrees(angle.toDouble()) + 360.0) % 360.0).toFloat()
                    onColor(Color.hsv(hue, sat, value))
                }
            },
    ) {
        Canvas(Modifier.fillMaxSize()) {
            drawCircle(
                brush = Brush.sweepGradient(
                    listOf(
                        Color.Red, Color.Yellow, Color.Green, Color.Cyan, Color.Blue, Color.Magenta, Color.Red,
                    ),
                ),
            )
            drawCircle(Color(0xEB1A1C22), radius = size.minDimension * 0.34f)
        }
    }
    Box(
        modifier = Modifier
            .padding(top = 8.dp)
            .fillMaxWidth()
            .height(110.dp)
            .pointerInput(hue) {
                detectDragGestures { change, _ ->
                    sat = (change.position.x / size.width).coerceIn(0f, 1f)
                    value = (1f - change.position.y / size.height).coerceIn(0f, 1f)
                    onColor(Color.hsv(hue, sat, value))
                }
            }
            .background(Brush.horizontalGradient(listOf(Color.White, hueColor)))
            .background(Brush.verticalGradient(listOf(Color.Transparent, Color.Black))),
    )
    val hex = "%06X".format(color.toArgb() and 0xFFFFFF)
    Text("#$hex", color = Color.White, fontSize = 13.sp, modifier = Modifier.padding(top = 8.dp))
    Row(horizontalArrangement = Arrangement.spacedBy(6.dp), modifier = Modifier.padding(top = 8.dp)) {
        recent.forEach { swatch ->
            Box(
                modifier = Modifier
                    .size(22.dp)
                    .clip(CircleShape)
                    .background(swatch)
                    .border(1.dp, if (swatch == color) Color.White else Line, CircleShape)
                    .clickable { onColor(swatch) },
            )
        }
    }
}

@Composable
private fun VerticalMeter(
    label: String,
    valueText: String,
    fraction: Float,
    onFraction: (Float) -> Unit,
    modifier: Modifier = Modifier,
) {
    Column(modifier, horizontalAlignment = Alignment.CenterHorizontally) {
        Text(label, color = Muted, fontSize = 11.sp)
        Text(valueText, color = Color.White, fontSize = 12.sp, fontWeight = FontWeight.SemiBold)
        Box(
            Modifier
                .padding(top = 6.dp)
                .weight(1f)
                .fillMaxWidth()
                .pointerInput(Unit) {
                    detectDragGestures { change, _ ->
                        val next = (1f - change.position.y / size.height.toFloat()).coerceIn(0f, 1f)
                        onFraction(next)
                    }
                },
        ) {
            Canvas(Modifier.fillMaxSize()) {
                val cx = size.width / 2f
                val clamped = fraction.coerceIn(0f, 1f)
                drawRoundRect(
                    color = Color(0x33FFFFFF),
                    topLeft = Offset(cx - 2.dp.toPx(), 0f),
                    size = androidx.compose.ui.geometry.Size(4.dp.toPx(), size.height),
                    cornerRadius = CornerRadius(2.dp.toPx()),
                )
                val y = ((1f - clamped) * size.height).coerceIn(8.dp.toPx(), size.height - 8.dp.toPx())
                drawCircle(color = Accent, radius = 7.dp.toPx(), center = Offset(cx, y))
            }
        }
    }
}

private fun linearChannel(c: Float): Float {
    val clamped = c.coerceIn(0f, 1f)
    return if (clamped <= 0.04045f) clamped / 12.92f else ((clamped + 0.055f) / 1.055f).pow(2.4f)
}

private fun liquifyLabel(mode: LiquifyMode): String {
    return when (mode) {
        LiquifyMode.Push -> "Push"
        LiquifyMode.TwirlCW -> "Twirl+"
        LiquifyMode.TwirlCCW -> "Twirl-"
        LiquifyMode.Pinch -> "Pinch"
        LiquifyMode.Expand -> "Expand"
        LiquifyMode.Reconstruct -> "Rebuild"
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
