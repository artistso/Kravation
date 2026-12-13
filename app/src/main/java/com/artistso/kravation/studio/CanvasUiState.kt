package com.artistso.kravation.studio

import androidx.compose.ui.graphics.Color

enum class StudioTool { Brush, Eraser, Lasso, RectSelect, Fill, Liquify }

enum class StudioPopover { Actions, Brush, Layers, Color, Select, Fill, Liquify, Filters, Guides }

enum class SelectionOp { Replace, Add, Subtract }

enum class LiquifyMode { Push, TwirlCW, TwirlCCW, Pinch, Expand, Reconstruct }

enum class FilterKind { Hsb, Blur, Halftone, Chroma }

enum class GuideKind { Off, OnePoint, TwoPoint, ThreePoint, Orthographic }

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
    val popover: StudioPopover? = null,
    val eyedropperArmed: Boolean = false,
    val debugOpen: Boolean = false,
    val selectionOp: SelectionOp = SelectionOp.Replace,
    val fillThreshold: Float = 0.08f,
    val quickShape: Boolean = false,
    val guide: GuideKind = GuideKind.Off,
    val assisted: Boolean = false,
    val liquifyMode: LiquifyMode = LiquifyMode.Push,
    val liquifyRadius: Float = 96f,
    val liquifyStrength: Float = 0.45f,
    val filterKind: FilterKind = FilterKind.Hsb,
    val hue: Float = 0f,
    val saturation: Float = 0f,
    val brightness: Float = 0f,
    val curveShadows: Float = 0f,
    val curveMids: Float = 0f,
    val curveHighlights: Float = 0f,
    val blurRadius: Float = 8f,
    val halftoneCell: Float = 6f,
    val chromaPx: Float = 3f,
) {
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
