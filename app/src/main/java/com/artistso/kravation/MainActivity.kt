package com.artistso.kravation

import android.content.ComponentCallbacks2
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import com.artistso.kravation.bridge.LayerSnapshot
import com.artistso.kravation.bridge.NativeRendererBridge
import com.artistso.kravation.debug.DebugOverlay
import com.artistso.kravation.input.LowLatencyCanvasView
import kotlin.math.abs
import kotlin.math.roundToInt

private class SwatchPreset(
    val name: String,
    val color: Color,
    val r: Float,
    val g: Float,
    val b: Float
)

private val StudioSwatches = listOf(
    SwatchPreset("Chalk", Color(0xFFF6F8FC), 0.965f, 0.973f, 0.988f),
    SwatchPreset("Cyan", Color(0xFF38BDF8), 0.220f, 0.741f, 0.973f),
    SwatchPreset("Coral", Color(0xFFFB7185), 0.984f, 0.443f, 0.522f),
    SwatchPreset("Amber", Color(0xFFFBBF24), 0.984f, 0.749f, 0.141f),
    SwatchPreset("Mint", Color(0xFF34D399), 0.204f, 0.827f, 0.600f)
)

private class SizePreset(val label: String, val radiusPx: Float)

private val StudioSizes = listOf(
    SizePreset("S", 10f),
    SizePreset("M", 22f),
    SizePreset("L", 46f)
)

private class BrushPresetUi(
    val name: String,
    val radiusScale: Float,
    val spacingRatio: Float,
    val grainScale: Float,
    val grainLocked: Boolean,
    val followAngle: Boolean,
    val sizeCurve: FloatArray,
    val alphaCurve: FloatArray,
    val grainContrast: Float,
    val grainBlend: Float,
    val opacity: Float,
    val shapeId: Int,
    val grainId: Int,
)

private val StudioBrushes = listOf(
    BrushPresetUi(
        name = "Studio Pen",
        radiusScale = 0.72f,
        spacingRatio = 0.08f,
        grainScale = 2.4f,
        grainLocked = true,
        followAngle = true,
        sizeCurve = floatArrayOf(0.12f, 0.34f, 0.72f, 1.0f),
        alphaCurve = floatArrayOf(0.72f, 0.86f, 0.96f, 1.0f),
        grainContrast = 0.40f,
        grainBlend = 0.0f,
        opacity = 1.0f,
        shapeId = 0,
        grainId = 0,
    ),
    BrushPresetUi(
        name = "Watercolor",
        radiusScale = 1.85f,
        spacingRatio = 0.20f,
        grainScale = 1.35f,
        grainLocked = true,
        followAngle = false,
        sizeCurve = floatArrayOf(0.62f, 0.78f, 0.92f, 1.0f),
        alphaCurve = floatArrayOf(0.28f, 0.42f, 0.58f, 0.72f),
        grainContrast = 1.05f,
        grainBlend = 0.0f,
        opacity = 0.32f,
        shapeId = 1,
        grainId = 0,
    ),
    BrushPresetUi(
        name = "Charcoal",
        radiusScale = 1.25f,
        spacingRatio = 0.09f,
        grainScale = 0.72f,
        grainLocked = true,
        followAngle = true,
        sizeCurve = floatArrayOf(0.22f, 0.48f, 0.78f, 1.0f),
        alphaCurve = floatArrayOf(0.30f, 0.55f, 0.82f, 1.0f),
        grainContrast = 1.70f,
        grainBlend = 1.0f,
        opacity = 0.90f,
        shapeId = 2,
        grainId = 1,
    ),
)

class MainActivity : ComponentActivity() {
    private lateinit var nativeBridge: NativeRendererBridge

    override fun onCreate(savedInstanceState: Bundle?) {
        enableEdgeToEdge()
        super.onCreate(savedInstanceState)

        WindowCompat.getInsetsController(window, window.decorView).apply {
            hide(WindowInsetsCompat.Type.systemBars())
            systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        }

        nativeBridge = NativeRendererBridge(assets)
        nativeBridge.setAvailMem(NativeRendererBridge.availMemBytes(this))

        setContent {
            MaterialTheme(colorScheme = darkColorScheme()) {
                KravationStudioWorkspace(nativeBridge = nativeBridge)
            }
        }
    }

    override fun onTrimMemory(level: Int) {
        super.onTrimMemory(level)
        if (!::nativeBridge.isInitialized) return
        if (level >= ComponentCallbacks2.TRIM_MEMORY_RUNNING_LOW) {
            nativeBridge.setAvailMem(NativeRendererBridge.availMemBytes(this))
        }
    }

    override fun onDestroy() {
        if (::nativeBridge.isInitialized) {
            nativeBridge.releaseEngine()
        }
        super.onDestroy()
    }
}

@Composable
private fun KravationStudioWorkspace(nativeBridge: NativeRendererBridge) {
    var canvasViewRef by remember { mutableStateOf<LowLatencyCanvasView?>(null) }
    var selectedSwatchIndex by remember { mutableIntStateOf(0) }
    var selectedSizeIndex by remember { mutableIntStateOf(1) }
    var selectedBrushIndex by remember { mutableIntStateOf(0) }
    var grainLocked by remember { mutableStateOf(true) }
    var heightTooth by remember { mutableStateOf(false) }
    var stylusOnly by remember { mutableStateOf(false) }
    var zoom by remember { mutableFloatStateOf(1f) }
    var rotationDeg by remember { mutableFloatStateOf(0f) }
    var tileMinX by remember { mutableIntStateOf(0) }
    var tileMinY by remember { mutableIntStateOf(0) }
    var tileMaxX by remember { mutableIntStateOf(0) }
    var tileMaxY by remember { mutableIntStateOf(0) }
    var undoCount by remember { mutableIntStateOf(0) }
    var redoCount by remember { mutableIntStateOf(0) }
    var layersOpen by remember { mutableStateOf(false) }
    var layers by remember { mutableStateOf(emptyList<LayerSnapshot>()) }
    var layerNames by remember { mutableStateOf(mapOf<Int, String>()) }
    var nextLayerName by remember { mutableIntStateOf(1) }
    var debugOpen by remember { mutableStateOf(false) }
    val gpuBadgeText = remember(nativeBridge) { nativeBridge.getGpuStatus() }

    LaunchedEffect(selectedBrushIndex, selectedSwatchIndex, selectedSizeIndex, grainLocked, heightTooth) {
        val brush = StudioBrushes[selectedBrushIndex]
        val swatch = StudioSwatches[selectedSwatchIndex]
        val size = StudioSizes[selectedSizeIndex]
        val curves = FloatArray(8)
        brush.sizeCurve.copyInto(curves, 0, 0, 4)
        brush.alphaCurve.copyInto(curves, 4, 0, 4)
        nativeBridge.applyBrushPreset(
            baseRadiusPx = size.radiusPx * brush.radiusScale,
            spacingRatio = brush.spacingRatio,
            grainScale = brush.grainScale,
            grainTexturized = grainLocked,
            followStrokeAngle = brush.followAngle,
            pressureCurves = curves,
            grainContrast = brush.grainContrast,
            grainBlend = if (heightTooth) 1f else 0f,
            shapeId = brush.shapeId,
            grainId = brush.grainId,
            srgbR = swatch.r,
            srgbG = swatch.g,
            srgbB = swatch.b,
            opacity = brush.opacity,
        )
    }

    Box(
        modifier = Modifier
            .fillMaxSize()
            .background(Color(0xFF14161B))
    ) {
        AndroidView(
            factory = { ctx ->
                LowLatencyCanvasView(ctx, nativeBridge).also { view ->
                    view.stylusOnlyMode = stylusOnly
                    canvasViewRef = view
                }
            },
            modifier = Modifier.fillMaxSize(),
            update = { view ->
                view.stylusOnlyMode = stylusOnly
                view.onViewportChanged = { z, rot, minX, minY, maxX, maxY ->
                    zoom = z
                    rotationDeg = rot
                    tileMinX = minX
                    tileMinY = minY
                    tileMaxX = maxX
                    tileMaxY = maxY
                }
                view.onHistoryChanged = { undo, redo ->
                    undoCount = undo
                    redoCount = redo
                }
                view.onLayersChanged = { incoming ->
                    val named = layerNames.toMutableMap()
                    var nextName = nextLayerName
                    for (layer in incoming) {
                        if (layer.id !in named) {
                            named[layer.id] = "Layer $nextName"
                            nextName += 1
                        }
                    }
                    named.keys.retainAll(incoming.map { it.id }.toSet())
                    layerNames = named
                    nextLayerName = nextName
                    layers = incoming
                }
                view.publishViewport()
            },
            onRelease = { view ->
                if (canvasViewRef === view) {
                    canvasViewRef = null
                }
                view.release()
            }
        )

        Surface(
            modifier = Modifier
                .align(Alignment.TopEnd)
                .padding(top = 12.dp, end = 12.dp),
            shape = RoundedCornerShape(22.dp),
            color = Color(0xCC1E222B),
            tonalElevation = 6.dp
        ) {
            Column(
                modifier = Modifier.padding(horizontal = 12.dp, vertical = 8.dp),
                verticalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                Row(
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(8.dp)
                ) {
                    HudChip(
                        label = "DBG",
                        selected = debugOpen,
                        onClick = { debugOpen = !debugOpen }
                    )
                    Text(
                        text = "Kravation · $gpuBadgeText",
                        color = Color(0xFFB8C2D6),
                        fontSize = 11.sp,
                        fontWeight = FontWeight.Medium
                    )
                    HudChip(
                        label = zoomLabel(zoom, rotationDeg, tileMinX, tileMinY, tileMaxX, tileMaxY),
                        selected = false,
                        onClick = { canvasViewRef?.fitToScreen() }
                    )
                    HudChip(label = "Fit", selected = false, onClick = { canvasViewRef?.fitToScreen() })
                    HudChip(
                        label = if (undoCount > 0) "Undo $undoCount" else "Undo",
                        selected = undoCount > 0,
                        onClick = { canvasViewRef?.requestUndo() }
                    )
                    HudChip(
                        label = if (redoCount > 0) "Redo $redoCount" else "Redo",
                        selected = redoCount > 0,
                        onClick = { canvasViewRef?.requestRedo() }
                    )
                    HudChip(
                        label = if (layersOpen) "Layers On" else "Layers",
                        selected = layersOpen,
                        onClick = { layersOpen = !layersOpen }
                    )
                    HudChip(
                        label = "Clear",
                        selected = false,
                        tint = Color(0x33F43F5E),
                        textColor = Color(0xFFFDA4AF),
                        onClick = { canvasViewRef?.clearCanvas() }
                    )
                    HudChip(
                        label = if (stylusOnly) "Stylus Only" else "Stylus + Touch",
                        selected = stylusOnly,
                        onClick = { stylusOnly = !stylusOnly }
                    )
                }

                Row(
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(8.dp)
                ) {
                    StudioBrushes.forEachIndexed { idx, brush ->
                        HudChip(
                            label = brush.name,
                            selected = idx == selectedBrushIndex,
                            onClick = {
                                selectedBrushIndex = idx
                                grainLocked = brush.grainLocked
                                heightTooth = brush.grainBlend >= 0.5f
                            }
                        )
                    }
                    HudChip(
                        label = if (grainLocked) "Grain Lock" else "Grain Move",
                        selected = grainLocked,
                        onClick = { grainLocked = !grainLocked }
                    )
                    HudChip(
                        label = if (heightTooth) "Height" else "Multiply",
                        selected = heightTooth,
                        onClick = { heightTooth = !heightTooth }
                    )
                    StudioSizes.forEachIndexed { idx, size ->
                        HudChip(
                            label = size.label,
                            selected = idx == selectedSizeIndex,
                            onClick = { selectedSizeIndex = idx }
                        )
                    }
                    StudioSwatches.forEachIndexed { idx, swatch ->
                        val isSelected = idx == selectedSwatchIndex
                        Box(
                            modifier = Modifier
                                .size(22.dp)
                                .clip(CircleShape)
                                .background(swatch.color)
                                .border(
                                    width = if (isSelected) 2.dp else 1.dp,
                                    color = if (isSelected) Color.White else Color(0x55000000),
                                    shape = CircleShape
                                )
                                .clickable { selectedSwatchIndex = idx }
                        )
                    }
                }
            }
        }

        if (layersOpen) {
            Box(modifier = Modifier.align(Alignment.CenterStart).fillMaxHeight()) {
                LayersPanel(
                    layers = layers,
                    names = layerNames,
                    canvas = canvasViewRef,
                )
            }
        }
        if (debugOpen) {
            DebugOverlay(
                nativeBridge = nativeBridge,
                modifier = Modifier.align(Alignment.BottomStart),
            )
        }
    }
}

@Composable
private fun HudChip(
    label: String,
    selected: Boolean,
    onClick: () -> Unit,
    tint: Color = if (selected) Color(0xFF3B82F6) else Color(0x33FFFFFF),
    textColor: Color = Color.White,
) {
    Box(
        modifier = Modifier
            .clip(RoundedCornerShape(10.dp))
            .background(tint)
            .clickable(onClick = onClick)
            .padding(horizontal = 8.dp, vertical = 4.dp),
        contentAlignment = Alignment.Center
    ) {
        Text(
            text = label,
            color = textColor,
            fontSize = 11.sp,
            fontWeight = FontWeight.SemiBold
        )
    }
}

private fun zoomLabel(
    zoom: Float,
    rotationDeg: Float,
    minTx: Int,
    minTy: Int,
    maxTx: Int,
    maxTy: Int,
): String {
    val pct = (zoom * 100f).roundToInt().coerceAtLeast(1)
    val wrapped = ((rotationDeg % 360f) + 360f) % 360f
    val rot = wrapped.roundToInt() % 360
    val angle = if (abs(wrapped) < 0.5f || abs(wrapped - 360f) < 0.5f) "" else " ${rot}°"
    return "$pct%$angle  $minTx–$maxTx×$minTy–$maxTy"
}
