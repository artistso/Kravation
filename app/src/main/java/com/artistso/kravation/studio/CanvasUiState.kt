package com.artistso.kravation.studio

import androidx.compose.ui.graphics.Color

enum class StudioTool { Brush, Eraser }

enum class StudioPopover { Actions, Brush, Layers, Color, Guides, Adjustments }

enum class EffectPanelTab(val label: String, val filterKind: Int) {
    Hsb("HSB", 0),
    Blur("Blur", 1),
    Halftone("Halftone", 2),
    Chromatic("Chromatic", 3),
    Liquify("Liquify", -1),
}

enum class LiquifyToolMode(val label: String, val nativeId: Int) {
    Push("Push", 0),
    TwirlCw("Twirl +", 1),
    TwirlCcw("Twirl -", 2),
    Pinch("Pinch", 3),
    Expand("Expand", 4),
    Reconstruct("Restore", 5),
}

enum class DrawingGuideMode(val label: String, val nativeId: Int) {
    Off("Off", 0),
    Ortho2D("2D Grid", 1),
    OnePoint("1-Point", 2),
    TwoPoint("2-Point", 3),
}

data class FilterDraft(
    val tab: EffectPanelTab = EffectPanelTab.Hsb,
    val hueDeg: Float = 0f,
    val saturation: Float = 0f,
    val brightness: Float = 0f,
    val useCurves: Boolean = false,
    val curveShadow: Float = 0.333f,
    val curveHighlight: Float = 0.667f,
    val blurRadiusPx: Float = 0f,
    val halftoneCellPx: Float = 12f,
    val aberrationPx: Float = 0f,
    val liquifyMode: LiquifyToolMode = LiquifyToolMode.Push,
    val liquifyRadiusPx: Float = 120f,
    val liquifyStrength: Float = 0.65f,
    val liquifyDistortion: Float = 0f,
)

data class BrushPresetSpec(
    val name: String,
    val spacing: Float,
    val hardness: Float,
    val shapeId: Int,
    val grainId: Int,
    val grainBlend: Float,
    val followAngle: Boolean,
    val grainScale: Float,
)

data class CanvasUiState(
    val tool: StudioTool = StudioTool.Brush,
    val sizePx: Float = 18f,
    val opacity: Float = 1f,
    val spacing: Float = 0.08f,
    val hardness: Float = 0.92f,
    val pressure: Float = 0.72f,
    val color: Color = Color(0xFF1C1A17),
    val recentColors: List<Color> = listOf(
        Color(0xFF1C1A17),
        Color(0xFFF4F1EA),
        Color(0xFFB42318),
        Color(0xFF1D4E89),
        Color(0xFF2F6B4F),
    ),
    val presetName: String = "Technical Pen",
    val shapeId: Int = 0,
    val grainId: Int = 0,
    val grainScale: Float = 2.2f,
    val grainBlend: Float = 0f,
    val followAngle: Boolean = true,
    val popover: StudioPopover? = null,
    val eyedropperArmed: Boolean = false,
    val debugOpen: Boolean = false,
    val quickShapeEnabled: Boolean = true,
    val guideMode: DrawingGuideMode = DrawingGuideMode.Off,
    val effectActive: Boolean = false,
    val filter: FilterDraft = FilterDraft(),
) {
    fun brushSlot() = BrushSlot(sizePx, opacity, spacing, hardness, pressure, shapeId, grainId, grainScale, grainBlend, followAngle)

    fun withBrushSlot(slot: BrushSlot): CanvasUiState = copy(
        sizePx = slot.size, opacity = slot.opacity, spacing = slot.spacing,
        hardness = slot.hardness, pressure = slot.pressure, shapeId = slot.shape,
        grainId = slot.grain, grainScale = slot.grainScale, grainBlend = slot.grainBlend,
        followAngle = slot.followsAngle, presetName = "Custom",
    )

    fun withPreset(preset: BrushPresetSpec): CanvasUiState = copy(
        presetName = preset.name, spacing = preset.spacing, hardness = preset.hardness,
        shapeId = preset.shapeId, grainId = preset.grainId, grainScale = preset.grainScale,
        grainBlend = preset.grainBlend, followAngle = preset.followAngle,
    )

    fun withColor(next: Color): CanvasUiState {
        val recent = listOf(next) + recentColors.filter { it != next }
        return copy(color = next, recentColors = recent.take(8))
    }

    companion object {
        val presets = listOf(
            BrushPresetSpec("Technical Pen", 0.06f, 0.96f, 0, 0, 0f, true, 2.2f),
            BrushPresetSpec("Soft Airbrush", 0.18f, 0.22f, 1, 0, 0f, false, 1.4f),
            BrushPresetSpec("Charcoal", 0.09f, 0.48f, 2, 1, 1f, true, 0.72f),
            BrushPresetSpec("Flat Marker", 0.12f, 0.78f, 0, 0, 0f, true, 1.8f),
        )

        fun sizeToSlider(px: Float): Float {
            val min = 0.5f
            val max = 256f
            val clamped = px.coerceIn(min, max)
            return (kotlin.math.ln(clamped / min) / kotlin.math.ln(max / min)).coerceIn(0f, 1f)
        }

        fun sliderToSize(t: Float): Float {
            val min = 0.5f
            val max = 256f
            return min * Math.pow((max / min).toDouble(), t.coerceIn(0f, 1f).toDouble()).toFloat()
        }
    }
}
