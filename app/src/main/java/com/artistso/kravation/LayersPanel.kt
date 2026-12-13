package com.artistso.kravation

import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Slider
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.artistso.kravation.bridge.LayerSnapshot
import com.artistso.kravation.bridge.NativeRendererBridge
import com.artistso.kravation.input.LowLatencyCanvasView
import kotlin.math.roundToInt

@Composable
fun LayersPanel(
    layers: List<LayerSnapshot>,
    names: Map<Int, String>,
    canvas: LowLatencyCanvasView?,
) {
    val selected = layers.firstOrNull { it.selected } ?: layers.firstOrNull()
    Column(
        modifier = Modifier
            .width(292.dp)
            .fillMaxHeight()
            .padding(start = 10.dp, top = 10.dp, bottom = 10.dp)
            .clip(RoundedCornerShape(18.dp))
            .background(Color(0xF01B1F27))
            .padding(10.dp)
            .verticalScroll(rememberScrollState()),
        verticalArrangement = Arrangement.spacedBy(8.dp)
    ) {
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.SpaceBetween,
            verticalAlignment = Alignment.CenterVertically
        ) {
            Text("Layers", color = Color.White, fontWeight = FontWeight.SemiBold, fontSize = 14.sp)
            Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                PanelChip("Add") {
                    val view = canvas ?: return@PanelChip
                    view.editDocument { view.glAddLayer() }
                }
                PanelChip("Delete") {
                    val view = canvas ?: return@PanelChip
                    val id = selected?.id ?: return@PanelChip
                    view.editDocument { view.glDeleteLayer(id) }
                }
            }
        }

        if (selected != null) {
            Text(
                text = names[selected.id] ?: "Layer ${selected.id}",
                color = Color(0xFFD5DCEC),
                fontSize = 12.sp,
                fontWeight = FontWeight.Medium
            )
            OpacitySlider(selected = selected, canvas = canvas)
            Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                PanelChip(if (selected.alphaLock) "Alpha Lock On" else "Alpha Lock", selected.alphaLock) {
                    val view = canvas ?: return@PanelChip
                    val id = selected.id
                    val next = !selected.alphaLock
                    view.editDocument { view.glSetLayerAlphaLock(id, next) }
                }
                PanelChip(if (selected.clippingMask) "Clip On" else "Clip", selected.clippingMask) {
                    val view = canvas ?: return@PanelChip
                    val id = selected.id
                    val next = !selected.clippingMask
                    view.editDocument { view.glSetLayerClipping(id, next) }
                }
            }
            Text("Blend", color = Color(0xFF9AA6BA), fontSize = 11.sp)
            NativeRendererBridge.BLEND_MODE_NAMES.chunked(3).forEach { row ->
                Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    row.forEach { name ->
                        val index = NativeRendererBridge.BLEND_MODE_NAMES.indexOf(name)
                        PanelChip(name, index == selected.blendMode) {
                            val view = canvas ?: return@PanelChip
                            val id = selected.id
                            view.editDocument { view.glSetLayerBlendMode(id, index) }
                        }
                    }
                }
            }
        }

        layers.forEachIndexed { hudIndex, layer ->
            val above = hudIndex > 0
            val below = hudIndex < layers.lastIndex
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .clip(RoundedCornerShape(10.dp))
                    .background(if (layer.selected) Color(0xFF2C4A86) else Color(0x332F3542))
                    .clickable {
                    val view = canvas ?: return@clickable
                    val id = layer.id
                    view.editDocument { view.glSelectLayer(id) }
                }
                    .padding(horizontal = 8.dp, vertical = 6.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(6.dp)
            ) {
                PanelChip(if (layer.visible) "Show" else "Hide", layer.visible) {
                    val view = canvas ?: return@PanelChip
                    val id = layer.id
                    val next = !layer.visible
                    view.editDocument { view.glSetLayerVisible(id, next) }
                }
                Column(modifier = Modifier.weight(1f)) {
                    Text(
                        text = names[layer.id] ?: "Layer ${layer.id}",
                        color = Color.White,
                        fontSize = 12.sp,
                        fontWeight = FontWeight.SemiBold
                    )
                    val mode = NativeRendererBridge.BLEND_MODE_NAMES.getOrElse(layer.blendMode) { "Normal" }
                    Text(
                        text = "$mode  ${(layer.opacity * 100f).roundToInt()}%  ${layer.tileCount} tiles",
                        color = Color(0xFFB7C0D0),
                        fontSize = 10.sp
                    )
                }
                PanelChip("Up", enabled = above) {
                    if (!above) return@PanelChip
                    val view = canvas ?: return@PanelChip
                    val id = layer.id
                    view.editDocument { view.glMoveLayer(id, -1) }
                }
                PanelChip("Down", enabled = below) {
                    if (!below) return@PanelChip
                    val view = canvas ?: return@PanelChip
                    val id = layer.id
                    view.editDocument { view.glMoveLayer(id, 1) }
                }
            }
        }
    }
}

@Composable
private fun OpacitySlider(selected: LayerSnapshot, canvas: LowLatencyCanvasView?) {
    var draft by remember(selected.id, selected.opacity) { mutableFloatStateOf(selected.opacity) }
    Text(
        text = "Opacity ${(draft * 100f).roundToInt()}%",
        color = Color(0xFFB7C0D0),
        fontSize = 11.sp
    )
    Slider(
        value = draft,
        onValueChange = { draft = it },
        onValueChangeFinished = {
            val view = canvas ?: return@Slider
            val id = selected.id
            val opacity = draft
            view.editDocument { view.glSetLayerOpacity(id, opacity) }
        },
        valueRange = 0f..1f,
    )
}

@Composable
private fun PanelChip(
    label: String,
    selected: Boolean = false,
    enabled: Boolean = true,
    onClick: () -> Unit,
) {
    val tint = when {
        !enabled -> Color(0x18FFFFFF)
        selected -> Color(0xFF3B82F6)
        else -> Color(0x33FFFFFF)
    }
    Text(
        text = label,
        color = if (enabled) Color.White else Color(0x66FFFFFF),
        fontSize = 10.sp,
        fontWeight = FontWeight.SemiBold,
        modifier = Modifier
            .clip(RoundedCornerShape(8.dp))
            .background(tint)
            .clickable(enabled = enabled, onClick = onClick)
            .padding(horizontal = 7.dp, vertical = 4.dp)
    )
}
