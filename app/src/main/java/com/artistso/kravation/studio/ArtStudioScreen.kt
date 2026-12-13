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
    var viewportTick by remember { mutableIntStateOf(0) }
    val brushPrefs = remember(context) { context.getSharedPreferences("brush_slots", android.content.Context.MODE_PRIVATE) }
    var brushSlots by remember { mutableStateOf((0 until 4).map { BrushSlot.decode(brushPrefs.getString("slot_$it", null)) }) }
    var selectedBrushSlot by remember { mutableIntStateOf(0) }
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

    fun leave() {
        if (ui.effectActive) closeEffectSession(commit = false)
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

        GlassColumn(
            modifier = Modifier
                .align(Alignment.CenterStart)
                .padding(start = 12.dp, top = 72.dp, bottom = 16.dp)
                .width(92.dp)
                .fillMaxHeight(),
        ) {
            Text("Size", color = Muted, fontSize = 11.sp)
            Text("${ui.sizePx.roundToInt()}", color = Color.White, fontSize = 13.sp, fontWeight = FontWeight.SemiBold)
            Slider(
                value = CanvasUiState.sizeToSlider(ui.sizePx),
                onValueChange = { ui = ui.copy(sizePx = CanvasUiState.sliderToSize(it)) },
                colors = sliderColors(),
            )
            Text("Opacity", color = Muted, fontSize = 11.sp, modifier = Modifier.padding(top = 8.dp))
            Text("${(ui.opacity * 100).roundToInt()}", color = Color.White, fontSize = 13.sp, fontWeight = FontWeight.SemiBold)
            Slider(
                value = ui.opacity,
                onValueChange = { ui = ui.copy(opacity = it.coerceIn(0.02f, 1f)) },
                valueRange = 0.02f..1f,
                colors = sliderColors(),
            )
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
            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.SpaceBetween, modifier = Modifier.fillMaxWidth()) {
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalAlignment = Alignment.CenterVertically) {
                    StudioChip("Gallery", false) { leave() }
                    StudioChip("Actions", ui.popover == StudioPopover.Actions) {
                        if (ui.effectActive) closeEffectSession(commit = false)
                        ui = ui.copy(popover = toggle(ui.popover, StudioPopover.Actions))
                    }
                    StudioChip("FX", ui.popover == StudioPopover.Adjustments || ui.effectActive) {
                        if (ui.effectActive) {
                            closeEffectSession(commit = false)
                        } else {
                            canvasView?.beginEffectSession()
                            ui = ui.copy(
                                effectActive = true,
                                popover = StudioPopover.Adjustments,
                                filter = FilterDraft(),
                            )
                        }
                    }
                    StudioChip("Guides", ui.popover == StudioPopover.Guides || ui.guideMode != DrawingGuideMode.Off) {
                        if (ui.effectActive) closeEffectSession(commit = false)
                        ui = ui.copy(popover = toggle(ui.popover, StudioPopover.Guides))
                    }
                    if (notice != null) Text(notice ?: "", color = Accent, fontSize = 12.sp)
                }
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    StudioChip("Brush", ui.tool == StudioTool.Brush && !ui.effectActive) {
                        if (ui.effectActive) closeEffectSession(commit = false)
                        ui = ui.copy(tool = StudioTool.Brush, popover = null)
                    }
                    StudioChip("Eraser", ui.tool == StudioTool.Eraser && !ui.effectActive) {
                        if (ui.effectActive) closeEffectSession(commit = false)
                        ui = ui.copy(tool = StudioTool.Eraser, popover = null)
                    }
                    StudioChip("Studio", ui.popover == StudioPopover.Brush) {
                        if (ui.effectActive) closeEffectSession(commit = false)
                        ui = ui.copy(popover = toggle(ui.popover, StudioPopover.Brush))
                    }
                    StudioChip("Layers", ui.popover == StudioPopover.Layers) {
                        if (ui.effectActive) closeEffectSession(commit = false)
                        ui = ui.copy(popover = toggle(ui.popover, StudioPopover.Layers))
                    }
                    Box(
                        modifier = Modifier
                            .size(28.dp)
                            .clip(CircleShape)
                            .background(ui.color)
                            .border(1.dp, Color.White, CircleShape)
                            .clickable {
                                if (ui.effectActive) closeEffectSession(commit = false)
                                ui = ui.copy(popover = toggle(ui.popover, StudioPopover.Color))
                            },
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
        if (ui.popover == StudioPopover.Guides) {
            Popover(Modifier.align(Alignment.TopStart).padding(start = 112.dp, top = 78.dp).width(260.dp)) {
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
            Popover(Modifier.align(Alignment.TopStart).padding(start = 112.dp, top = 78.dp).width(296.dp)) {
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
            Popover(Modifier.align(Alignment.TopEnd).padding(end = 16.dp, top = 78.dp).width(280.dp)) {
                CanvasUiState.presets.forEach { preset ->
                    StudioChip(preset.name, ui.presetName == preset.name) {
                        ui = ui.copy(
                            presetName = preset.name,
                            spacing = preset.spacing,
                            hardness = preset.hardness,
                            shapeId = preset.shapeId,
                            grainId = preset.grainId,
                            grainScale = preset.grainScale,
                            grainBlend = preset.grainBlend,
                            followAngle = preset.followAngle,
                            tool = StudioTool.Brush,
                        )
                    }
                }
                LabeledSlider("Spacing", ui.spacing, 0.02f, 0.4f) { ui = ui.copy(spacing = it) }
                LabeledSlider("Hardness", ui.hardness, 0f, 1f) { ui = ui.copy(hardness = it) }
                LabeledSlider("Pressure", ui.pressure, 0f, 1f) { ui = ui.copy(pressure = it) }
                Text("Tip", color = Muted, fontSize = 11.sp)
                Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    listOf("Round", "Soft", "Rough").forEachIndexed { index, label ->
                        StudioChip(label, ui.shapeId == index) { ui = ui.copy(shapeId = index, presetName = "Custom") }
                    }
                }
                Text("Grain", color = Muted, fontSize = 11.sp)
                Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    listOf("Paper", "Tooth").forEachIndexed { index, label ->
                        StudioChip(label, ui.grainId == index) { ui = ui.copy(grainId = index, presetName = "Custom") }
                    }
                    StudioChip("Follow", ui.followAngle) { ui = ui.copy(followAngle = !ui.followAngle, presetName = "Custom") }
                }
                LabeledSlider("Grain scale", ui.grainScale, 0.2f, 4f) { ui = ui.copy(grainScale = it, presetName = "Custom") }
                LabeledSlider("Grain blend", ui.grainBlend, 0f, 1f) { ui = ui.copy(grainBlend = it, presetName = "Custom") }
                Text("Brush slots", color = Muted, fontSize = 11.sp)
                Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    brushSlots.forEachIndexed { index, slot ->
                        StudioChip("${index + 1}${if (slot != null) " •" else ""}", selectedBrushSlot == index) {
                            selectedBrushSlot = index
                        }
                    }
                }
                Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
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
private fun GlassColumn(modifier: Modifier, content: @Composable () -> Unit) {
    Box(
        modifier = modifier
            .clip(RoundedCornerShape(18.dp))
            .background(Glass)
            .border(1.dp, Line, RoundedCornerShape(18.dp)),
    ) {
        Box(Modifier.matchParentSize().pointerInteropFilter { true })
        Column(
            modifier = Modifier.padding(10.dp),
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
