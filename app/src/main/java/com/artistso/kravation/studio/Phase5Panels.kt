package com.artistso.kravation.studio

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Slider
import androidx.compose.material3.SliderDefaults
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.artistso.kravation.ui.HiveCellShape
import com.artistso.kravation.ui.HiveGold
import com.artistso.kravation.ui.HiveMuted
import com.artistso.kravation.ui.HiveLine
import com.artistso.kravation.ui.HiveRaised
import com.artistso.kravation.ui.HiveOnGold
import com.artistso.kravation.ui.HiveText
import kotlin.math.cos
import kotlin.math.roundToInt
import kotlin.math.sin

private val PanelAccent = HiveGold
private val PanelMuted = HiveMuted
private val PanelLine = HiveLine

@Composable
internal fun GuidesPanel(
    quickShapeEnabled: Boolean,
    guideMode: DrawingGuideMode,
    onToggleQuickShape: () -> Unit,
    onSelectGuide: (DrawingGuideMode) -> Unit,
) {
    Text("QuickShape", color = PanelMuted, fontSize = 11.sp)
    FxChip(
        label = if (quickShapeEnabled) "Hold-to-Snap: ON" else "Hold-to-Snap: OFF",
        selected = quickShapeEnabled,
        onClick = onToggleQuickShape,
        modifier = Modifier.fillMaxWidth(),
    )
    Text("Perspective Assist", color = PanelMuted, fontSize = 11.sp, modifier = Modifier.padding(top = 8.dp))
    Row(horizontalArrangement = Arrangement.spacedBy(6.dp), modifier = Modifier.fillMaxWidth()) {
        DrawingGuideMode.entries.take(2).forEach { mode ->
            FxChip(
                label = mode.label,
                selected = guideMode == mode,
                onClick = { onSelectGuide(mode) },
                modifier = Modifier.weight(1f),
            )
        }
    }
    Row(horizontalArrangement = Arrangement.spacedBy(6.dp), modifier = Modifier.fillMaxWidth()) {
        DrawingGuideMode.entries.drop(2).forEach { mode ->
            FxChip(
                label = mode.label,
                selected = guideMode == mode,
                onClick = { onSelectGuide(mode) },
                modifier = Modifier.weight(1f),
            )
        }
    }
}

@Composable
internal fun AdjustmentsPanel(
    draft: FilterDraft,
    onUpdate: (FilterDraft) -> Unit,
    onResetLiquify: () -> Unit,
    onApply: () -> Unit,
    onCancel: () -> Unit,
) {
    Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
        Row(horizontalArrangement = Arrangement.spacedBy(4.dp), modifier = Modifier.fillMaxWidth()) {
            EffectPanelTab.entries.take(3).forEach { tab ->
                FxChip(
                    label = tab.label,
                    selected = draft.tab == tab,
                    onClick = { onUpdate(draft.copy(tab = tab)) },
                    modifier = Modifier.weight(1f),
                )
            }
        }
        Row(horizontalArrangement = Arrangement.spacedBy(4.dp), modifier = Modifier.fillMaxWidth()) {
            EffectPanelTab.entries.drop(3).forEach { tab ->
                FxChip(
                    label = tab.label,
                    selected = draft.tab == tab,
                    onClick = { onUpdate(draft.copy(tab = tab)) },
                    modifier = Modifier.weight(1f),
                )
            }
        }

        when (draft.tab) {
            EffectPanelTab.Hsb -> {
                FxSlider("Hue", "${draft.hueDeg.roundToInt()}°", draft.hueDeg, -180f, 180f) {
                    onUpdate(draft.copy(hueDeg = it))
                }
                FxSlider("Saturation", "${(draft.saturation * 100).roundToInt()}%", draft.saturation, -1f, 1f) {
                    onUpdate(draft.copy(saturation = it))
                }
                FxSlider("Brightness", "${(draft.brightness * 100).roundToInt()}%", draft.brightness, -1f, 1f) {
                    onUpdate(draft.copy(brightness = it))
                }
                FxChip(
                    label = if (draft.useCurves) "Tone Curves: ON" else "Tone Curves: OFF",
                    selected = draft.useCurves,
                    onClick = { onUpdate(draft.copy(useCurves = !draft.useCurves)) },
                    modifier = Modifier.fillMaxWidth(),
                )
                if (draft.useCurves) {
                    FxSlider("Shadows", "${(draft.curveShadow * 100).roundToInt()}%", draft.curveShadow, 0f, 1f) {
                        onUpdate(draft.copy(curveShadow = it))
                    }
                    FxSlider("Highlights", "${(draft.curveHighlight * 100).roundToInt()}%", draft.curveHighlight, 0f, 1f) {
                        onUpdate(draft.copy(curveHighlight = it))
                    }
                }
            }

            EffectPanelTab.Blur -> {
                FxSlider("Gaussian Blur", "${draft.blurRadiusPx.roundToInt()} px", draft.blurRadiusPx, 0f, 128f) {
                    onUpdate(draft.copy(blurRadiusPx = it))
                }
            }

            EffectPanelTab.Halftone -> {
                FxSlider("Dot Cell", "${draft.halftoneCellPx.roundToInt()} px", draft.halftoneCellPx, 4f, 48f) {
                    onUpdate(draft.copy(halftoneCellPx = it))
                }
            }

            EffectPanelTab.Chromatic -> {
                FxSlider("Aberration", "${draft.aberrationPx.roundToInt()} px", draft.aberrationPx, -24f, 24f) {
                    onUpdate(draft.copy(aberrationPx = it))
                }
            }

            EffectPanelTab.Liquify -> {
                Row(horizontalArrangement = Arrangement.spacedBy(4.dp), modifier = Modifier.fillMaxWidth()) {
                    LiquifyToolMode.entries.take(3).forEach { mode ->
                        FxChip(
                            label = mode.label,
                            selected = draft.liquifyMode == mode,
                            onClick = { onUpdate(draft.copy(liquifyMode = mode)) },
                            modifier = Modifier.weight(1f),
                        )
                    }
                }
                Row(horizontalArrangement = Arrangement.spacedBy(4.dp), modifier = Modifier.fillMaxWidth()) {
                    LiquifyToolMode.entries.drop(3).forEach { mode ->
                        FxChip(
                            label = mode.label,
                            selected = draft.liquifyMode == mode,
                            onClick = { onUpdate(draft.copy(liquifyMode = mode)) },
                            modifier = Modifier.weight(1f),
                        )
                    }
                }
                FxSlider("Size", "${draft.liquifyRadiusPx.roundToInt()} px", draft.liquifyRadiusPx, 24f, 360f) {
                    onUpdate(draft.copy(liquifyRadiusPx = it))
                }
                FxSlider("Pressure", "${(draft.liquifyStrength * 100).roundToInt()}%", draft.liquifyStrength, 0.1f, 1f) {
                    onUpdate(draft.copy(liquifyStrength = it))
                }
                FxSlider("Distortion", "${(draft.liquifyDistortion * 100).roundToInt()}%", draft.liquifyDistortion, 0f, 1f) {
                    onUpdate(draft.copy(liquifyDistortion = it))
                }
                FxChip(
                    label = "Reset Mesh",
                    selected = false,
                    onClick = onResetLiquify,
                    modifier = Modifier.fillMaxWidth(),
                )
            }
        }

        Row(
            horizontalArrangement = Arrangement.spacedBy(8.dp),
            modifier = Modifier.fillMaxWidth().padding(top = 4.dp),
        ) {
            FxChip("Cancel", false, onCancel, Modifier.weight(1f))
            FxChip("Apply", true, onApply, Modifier.weight(1f))
        }
    }
}

@Composable
internal fun PerspectiveGuideOverlay(
    mode: DrawingGuideMode,
    canvasWidth: Float,
    canvasHeight: Float,
    canvasToScreen: FloatArray,
    viewportTick: Int,
) {
    if (mode == DrawingGuideMode.Off || canvasWidth <= 0f || canvasHeight <= 0f) return
    val guideColor = Color(0x66FFC857)
    val vpColor = Color(0xCCFFC857)

    Canvas(modifier = Modifier.fillMaxSize()) {
        // Touch viewportTick so Compose redraws when camera moves.
        val _tick = viewportTick
        fun map(cx: Float, cy: Float): Offset {
            val sx = canvasToScreen[0] * cx + canvasToScreen[1] * cy + canvasToScreen[2]
            val sy = canvasToScreen[3] * cx + canvasToScreen[4] * cy + canvasToScreen[5]
            return Offset(sx, sy)
        }

        when (mode) {
            DrawingGuideMode.Off -> Unit
            DrawingGuideMode.Ortho2D -> {
                val step = 128f
                var x = 0f
                while (x <= canvasWidth) {
                    drawLine(guideColor, map(x, 0f), map(x, canvasHeight), strokeWidth = 1f)
                    x += step
                }
                var y = 0f
                while (y <= canvasHeight) {
                    drawLine(guideColor, map(0f, y), map(canvasWidth, y), strokeWidth = 1f)
                    y += step
                }
            }
            DrawingGuideMode.OnePoint -> {
                val vpX = canvasWidth * 0.5f
                val vpY = canvasHeight * 0.45f
                val vpScreen = map(vpX, vpY)
                drawLine(vpColor, map(0f, vpY), map(canvasWidth, vpY), strokeWidth = 1.5f)
                val rayLen = maxOf(canvasWidth, canvasHeight) * 1.4f
                for (i in 0 until 16) {
                    val ang = (i * Math.PI * 2.0 / 16.0).toFloat()
                    val end = map(vpX + cos(ang) * rayLen, vpY + sin(ang) * rayLen)
                    drawLine(guideColor, vpScreen, end, strokeWidth = 1f)
                }
                drawCircle(vpColor, radius = 6f, center = vpScreen)
            }
            DrawingGuideMode.TwoPoint -> {
                val vpY = canvasHeight * 0.45f
                val vp1 = Offset(canvasWidth * 0.14f, vpY)
                val vp2 = Offset(canvasWidth * 0.86f, vpY)
                drawLine(vpColor, map(0f, vpY), map(canvasWidth, vpY), strokeWidth = 1.5f)
                val rayLen = maxOf(canvasWidth, canvasHeight) * 1.6f
                listOf(vp1, vp2).forEach { vp ->
                    val vpScreen = map(vp.x, vp.y)
                    for (i in 0 until 12) {
                        val ang = (i * Math.PI * 2.0 / 12.0).toFloat()
                        val end = map(vp.x + cos(ang) * rayLen, vp.y + sin(ang) * rayLen)
                        drawLine(guideColor, vpScreen, end, strokeWidth = 1f)
                    }
                    drawCircle(vpColor, radius = 6f, center = vpScreen)
                }
            }
        }
    }
}

@Composable
private fun FxChip(
    label: String,
    selected: Boolean,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
) {
    Row(
        horizontalArrangement = Arrangement.Center,
        verticalAlignment = Alignment.CenterVertically,
        modifier = modifier
            .clip(HiveCellShape)
            .background(if (selected) PanelAccent else HiveRaised)
            .border(1.dp, if (selected) PanelAccent else PanelLine, HiveCellShape)
            .clickable(onClick = onClick)
            .padding(horizontal = 8.dp, vertical = 6.dp),
    ) {
        Text(
            text = label,
            color = if (selected) HiveOnGold else HiveText,
            fontSize = 11.sp,
            fontWeight = FontWeight.Medium,
            maxLines = 1,
        )
    }
}

@Composable
private fun FxSlider(
    label: String,
    valueText: String,
    value: Float,
    min: Float,
    max: Float,
    onChange: (Float) -> Unit,
) {
    Column(modifier = Modifier.fillMaxWidth()) {
        Row(
            horizontalArrangement = Arrangement.SpaceBetween,
            modifier = Modifier.fillMaxWidth(),
        ) {
            Text(label, color = PanelMuted, fontSize = 11.sp)
            Text(valueText, color = Color.White, fontSize = 11.sp, fontWeight = FontWeight.SemiBold)
        }
        Slider(
            value = value.coerceIn(min, max),
            onValueChange = onChange,
            valueRange = min..max,
            colors = SliderDefaults.colors(
                thumbColor = PanelAccent,
                activeTrackColor = PanelAccent,
                inactiveTrackColor = Color(0xFF5A5548),
            ),
        )
    }
}
