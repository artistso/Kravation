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
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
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
import androidx.compose.runtime.rememberUpdatedState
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
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.progressBarRangeInfo
import androidx.compose.ui.semantics.ProgressBarRangeInfo
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.semantics.setProgress
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.input.pointer.pointerInteropFilter
import androidx.compose.ui.platform.LocalContext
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
import com.artistso.kravation.gallery.GalleryProject
import com.artistso.kravation.input.LowLatencyCanvasView
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.ByteArrayOutputStream
import java.io.File
import kotlin.math.atan2
import kotlin.math.roundToInt

private val Glass = Color(0xF2171B21)
private val Line = Color(0x2BFFFFFF)
private val Accent = Color(0xFFFF795F)
private val Muted = Color(0xFFA6AFBB)
private val TextBright = Color(0xFFF4F3F0)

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

        // A narrow, responsive rail keeps the working canvas open on phones and tablets.
        BoxWithConstraints(
            modifier = Modifier.align(Alignment.CenterStart)
                .padding(start = 10.dp, top = 68.dp, bottom = 10.dp)
                .width(68.dp).fillMaxHeight(),
        ) {
            val controlHeight = ((maxHeight.value - 152f) / 2f).coerceIn(30f, 96f).dp
            GlassColumn(Modifier.fillMaxSize()) {
                RailSlider("SIZE", "${ui.sizePx.roundToInt()}", CanvasUiState.sizeToSlider(ui.sizePx), controlHeight) {
                    ui = ui.copy(sizePx = CanvasUiState.sliderToSize(it))
                }
                RailSlider("OPACITY", "${(ui.opacity * 100).roundToInt()}%", (ui.opacity - 0.02f) / 0.98f, controlHeight) {
                    ui = ui.copy(opacity = 0.02f + it * 0.98f)
                }
                Spacer(Modifier.weight(1f, fill = false))
                RailIcon(Icons.Outlined.Colorize, "Pick color", ui.eyedropperArmed) {
                    ui = ui.copy(eyedropperArmed = !ui.eyedropperArmed)
                }
                Row(horizontalArrangement = Arrangement.Center, modifier = Modifier.fillMaxWidth()) {
                    RailIcon(Icons.Outlined.Undo, "Undo", false, undoCount > 0) { canvasView?.requestUndo() }
                    RailIcon(Icons.Outlined.Redo, "Redo", false, redoCount > 0) { canvasView?.requestRedo() }
                }
            }
        }

        StudioTopBar(modifier = Modifier.align(Alignment.TopCenter).padding(horizontal = 10.dp, vertical = 10.dp)) {
            TopTool(Icons.Outlined.ArrowBack, "Gallery", false) { leave() }
            TopDivider()
            TopTool(Icons.Outlined.Brush, "Brush", ui.tool == StudioTool.Brush && !ui.effectActive) {
                if (ui.effectActive) closeEffectSession(commit = false)
                ui = ui.copy(tool = StudioTool.Brush, popover = null)
            }
            TopTool(Icons.Outlined.FormatColorReset, "Eraser", ui.tool == StudioTool.Eraser && !ui.effectActive) {
                if (ui.effectActive) closeEffectSession(commit = false)
                ui = ui.copy(tool = StudioTool.Eraser, popover = null)
            }
            TopTool(Icons.Outlined.Tune, "Studio", ui.popover == StudioPopover.Brush) {
                if (ui.effectActive) closeEffectSession(commit = false)
                ui = ui.copy(popover = toggle(ui.popover, StudioPopover.Brush))
            }
            TopDivider()
            TopTool(Icons.Outlined.Layers, "Layers", ui.popover == StudioPopover.Layers) {
                if (ui.effectActive) closeEffectSession(commit = false)
                ui = ui.copy(popover = toggle(ui.popover, StudioPopover.Layers))
            }
            Column(
                modifier = Modifier.width(52.dp).height(46.dp).clip(RoundedCornerShape(10.dp))
                    .clickable {
                        if (ui.effectActive) closeEffectSession(commit = false)
                        ui = ui.copy(popover = toggle(ui.popover, StudioPopover.Color))
                    }.semantics { contentDescription = "Color" },
                horizontalAlignment = Alignment.CenterHorizontally,
                verticalArrangement = Arrangement.Center,
            ) {
                Box(Modifier.size(20.dp).clip(CircleShape).background(ui.color).border(1.5.dp, TextBright, CircleShape))
                Text("Color", color = Muted, fontSize = 9.sp, lineHeight = 11.sp)
            }
            TopTool(Icons.Outlined.AutoAwesome, "Effects", ui.popover == StudioPopover.Adjustments || ui.effectActive) {
                if (ui.effectActive) closeEffectSession(commit = false)
                else {
                    canvasView?.beginEffectSession()
                    ui = ui.copy(effectActive = true, popover = StudioPopover.Adjustments, filter = FilterDraft())
                }
            }
            TopTool(Icons.Outlined.GridOn, "Guides", ui.popover == StudioPopover.Guides || ui.guideMode != DrawingGuideMode.Off) {
                if (ui.effectActive) closeEffectSession(commit = false)
                ui = ui.copy(popover = toggle(ui.popover, StudioPopover.Guides))
            }
            TopDivider()
            TopTool(Icons.Outlined.Settings, "Actions", ui.popover == StudioPopover.Actions) {
                if (ui.effectActive) closeEffectSession(commit = false)
                ui = ui.copy(popover = toggle(ui.popover, StudioPopover.Actions))
            }
            TopTool(Icons.Outlined.BugReport, "Debug", ui.debugOpen) { ui = ui.copy(debugOpen = !ui.debugOpen) }
            if (notice != null) Text(notice ?: "", color = Accent, fontSize = 11.sp, modifier = Modifier.padding(horizontal = 8.dp))
        }

        if (ui.popover == StudioPopover.Actions) {
            Popover(Modifier.align(Alignment.TopStart).padding(start = 88.dp, top = 72.dp, bottom = 10.dp).width(240.dp)) {
                PanelTitle("ACTIONS")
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
            Popover(Modifier.align(Alignment.TopStart).padding(start = 88.dp, top = 72.dp, bottom = 10.dp).width(260.dp)) {
                PanelTitle("DRAWING GUIDES")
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
            Popover(Modifier.align(Alignment.TopStart).padding(start = 88.dp, top = 72.dp, bottom = 10.dp).width(296.dp)) {
                PanelTitle("ADJUSTMENTS")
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
            Popover(Modifier.align(Alignment.TopEnd).padding(end = 10.dp, top = 72.dp, bottom = 10.dp).width(280.dp)) {
                PanelTitle("BRUSH STUDIO")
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
            Popover(Modifier.align(Alignment.TopEnd).padding(end = 10.dp, top = 72.dp, bottom = 10.dp).width(300.dp).fillMaxHeight(0.72f)) {
                PanelTitle("LAYERS")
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
            Popover(Modifier.align(Alignment.TopEnd).padding(end = 10.dp, top = 72.dp, bottom = 10.dp).width(280.dp)) {
                PanelTitle("COLOR")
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
private fun StudioTopBar(modifier: Modifier, content: @Composable RowScope.() -> Unit) {
    Box(
        modifier.fillMaxWidth().clip(RoundedCornerShape(14.dp)).background(Glass)
            .border(1.dp, Line, RoundedCornerShape(14.dp)),
    ) {
        Box(Modifier.matchParentSize().pointerInteropFilter { true })
        Row(
            modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()).padding(horizontal = 6.dp, vertical = 4.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(2.dp),
            content = content,
        )
    }
}

@Composable
private fun TopDivider() {
    Box(Modifier.padding(horizontal = 5.dp).width(1.dp).height(24.dp).background(Line))
}

@Composable
private fun TopTool(icon: ImageVector, label: String, selected: Boolean, onClick: () -> Unit) {
    Column(
        modifier = Modifier.width(52.dp).height(46.dp).clip(RoundedCornerShape(10.dp))
            .background(if (selected) Color(0x2BFF795F) else Color.Transparent)
            .clickable(onClick = onClick).semantics { contentDescription = label },
        horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.Center,
    ) {
        Icon(icon, contentDescription = null, modifier = Modifier.size(19.dp), tint = if (selected) Accent else TextBright)
        Text(label, color = if (selected) Accent else Muted, fontSize = 9.sp, lineHeight = 11.sp)
    }
}

@Composable
private fun RailIcon(icon: ImageVector, label: String, selected: Boolean, enabled: Boolean = true, onClick: () -> Unit) {
    Box(
        modifier = Modifier.size(27.dp).clip(RoundedCornerShape(7.dp))
            .background(if (selected) Color(0x3DFF795F) else Color.Transparent)
            .clickable(enabled = enabled, onClick = onClick).semantics { contentDescription = label },
        contentAlignment = Alignment.Center,
    ) {
        Icon(icon, contentDescription = null, modifier = Modifier.size(18.dp),
            tint = if (!enabled) Color(0xFF5B6068) else if (selected) Accent else TextBright)
    }
}

@Composable
private fun RailSlider(label: String, display: String, value: Float, height: Dp, onChange: (Float) -> Unit) {
    val currentOnChange by rememberUpdatedState(onChange)
    val normalized = value.coerceIn(0f, 1f)
    Column(horizontalAlignment = Alignment.CenterHorizontally, modifier = Modifier.fillMaxWidth()) {
        Text(label, color = Muted, fontSize = 8.sp, fontWeight = FontWeight.SemiBold, letterSpacing = 0.5.sp, lineHeight = 10.sp)
        Text(display, color = TextBright, fontSize = 11.sp, fontWeight = FontWeight.Medium, lineHeight = 13.sp)
        Canvas(
            modifier = Modifier.width(44.dp).height(height)
                .semantics {
                    contentDescription = label
                    progressBarRangeInfo = ProgressBarRangeInfo(normalized, 0f..1f)
                    setProgress { next -> currentOnChange(next.coerceIn(0f, 1f)); true }
                }
                .pointerInput(Unit) {
                    detectTapGestures { position -> currentOnChange((1f - position.y / size.height).coerceIn(0f, 1f)) }
                }
                .pointerInput(Unit) {
                    detectDragGestures { change, _ ->
                        currentOnChange((1f - change.position.y / size.height).coerceIn(0f, 1f))
                        change.consume()
                    }
                },
        ) {
            val trackW = 5.dp.toPx()
            val top = 5.dp.toPx()
            val bottom = size.height - top
            val x = size.width / 2f
            val thumbY = bottom - (bottom - top) * normalized
            drawRoundRect(Color(0xFF434B55), topLeft = Offset(x - trackW / 2f, top),
                size = androidx.compose.ui.geometry.Size(trackW, bottom - top), cornerRadius = CornerRadius(trackW))
            drawRoundRect(Accent, topLeft = Offset(x - trackW / 2f, thumbY),
                size = androidx.compose.ui.geometry.Size(trackW, bottom - thumbY), cornerRadius = CornerRadius(trackW))
            drawCircle(TextBright, radius = 6.dp.toPx(), center = Offset(x, thumbY))
        }
    }
}

@Composable
private fun PanelTitle(title: String) {
    Column(Modifier.fillMaxWidth().padding(bottom = 4.dp)) {
        Text(title, color = TextBright, fontSize = 11.sp, letterSpacing = 1.5.sp, fontWeight = FontWeight.Bold)
        Box(Modifier.padding(top = 8.dp).fillMaxWidth().height(1.dp).background(Line))
    }
}

@OptIn(ExperimentalComposeUiApi::class)
@Composable
private fun GlassColumn(modifier: Modifier, content: @Composable ColumnScope.() -> Unit) {
    Box(
        modifier = modifier
            .clip(RoundedCornerShape(14.dp))
            .background(Glass)
            .border(1.dp, Line, RoundedCornerShape(14.dp)),
    ) {
        Box(Modifier.matchParentSize().pointerInteropFilter { true })
        Column(
            modifier = Modifier.fillMaxSize().padding(horizontal = 6.dp, vertical = 8.dp),
            horizontalAlignment = Alignment.CenterHorizontally,
            verticalArrangement = Arrangement.spacedBy(3.dp),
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
            .background(if (selected) Color(0x3DFF795F) else Color(0x0FFFFFFF))
            .border(1.dp, if (selected) Color(0x99FF795F) else Color(0x14FFFFFF), RoundedCornerShape(9.dp))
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
        Row(
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(8.dp),
            modifier = Modifier.fillMaxWidth().clip(RoundedCornerShape(9.dp))
                .background(if (layer.selected) Color(0x28FF795F) else Color(0x0AFFFFFF))
                .padding(horizontal = 8.dp, vertical = 7.dp),
        ) {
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
