package com.artistso.kravation.studio

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.rememberScrollState
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.input.pointer.pointerInteropFilter
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.selected
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.artistso.kravation.bridge.LayerSnapshot
import com.artistso.kravation.ui.HiveCellShape
import com.artistso.kravation.ui.HiveGold
import com.artistso.kravation.ui.HiveLine
import com.artistso.kravation.ui.HiveMuted
import com.artistso.kravation.ui.HivePanelBrush
import com.artistso.kravation.ui.HivePanelShape
import com.artistso.kravation.ui.HiveRaised
import com.artistso.kravation.ui.HiveSelected
import com.artistso.kravation.ui.HiveText

// One redraw composites at most 96 tiles; do not show a partial stale frame.
internal fun flipbookSupportsCanvas(width: Int, height: Int): Boolean =
    width > 0 && height > 0 && ((width.toLong() + 255) / 256) * ((height.toLong() + 255) / 256) <= 96

// The layer list is supplied top-first by the renderer; time runs bottom-first.
internal fun flipbookFrames(layers: List<LayerSnapshot>): List<LayerSnapshot> = layers.asReversed()
internal fun nextFlipbookFrame(layers: List<LayerSnapshot>): Int? {
    val frames = flipbookFrames(layers)
    if (frames.isEmpty()) return null
    val current = frames.indexOfFirst { it.selected }
    return frames[(current + 1).coerceAtLeast(0) % frames.size].id
}

// Preview timing uses elapsed monotonic time, so late render requests skip
// obsolete frames rather than accumulating drift. The arithmetic stays bounded.
internal fun flipbookFrameAt(start: Int, count: Int, elapsedMs: Long, fps: Int): Int? {
    if (count <= 0 || start !in 0 until count || elapsedMs < 0 || fps !in 1..24) return null
    val seconds = (elapsedMs / 1000) % count
    val wholeFrames = (seconds * fps + (elapsedMs % 1000) * fps / 1000) % count
    return ((start.toLong() + wholeFrames) % count).toInt()
}

@OptIn(androidx.compose.ui.ExperimentalComposeUiApi::class)
@Composable
internal fun LayerFlipbook(
    layers: List<LayerSnapshot>, playing: Boolean, fps: Int, onionSkin: Boolean, notice: String?, modifier: Modifier = Modifier,
    onSelect: (Int) -> Unit, onAdd: () -> Unit, onPlay: () -> Unit, onRate: () -> Unit,
    onOnion: () -> Unit, onExportFrame: () -> Unit, onExportSequence: () -> Unit, onClose: () -> Unit,
) {
    Box(modifier.clip(HivePanelShape).background(HivePanelBrush).border(1.dp, HiveLine, HivePanelShape)) {
        Box(Modifier.matchParentSize().pointerInteropFilter { true })
        Column(Modifier.padding(horizontal = 10.dp, vertical = 8.dp)) {
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically) {
                Text("LAYER FLIPBOOK", color = HiveGold, fontSize = 10.sp,
                    fontWeight = FontWeight.Bold, letterSpacing = 1.sp)
                FlipbookAction("Close", onClose)
            }
            Row(Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                horizontalArrangement = Arrangement.spacedBy(3.dp)) {
                FlipbookAction(if (playing) "Pause" else "Play", onPlay)
                FlipbookAction("$fps fps", onRate)
                FlipbookAction("Onion", onOnion, isSelected = onionSkin)
                FlipbookAction("+ Frame", onAdd)
                FlipbookAction("Frame PNG", onExportFrame)
                FlipbookAction("Frames ZIP", onExportSequence)
            }
            Row(Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                horizontalArrangement = Arrangement.spacedBy(2.dp)) {
                flipbookFrames(layers).forEachIndexed { index, layer ->
                    Box(Modifier.size(54.dp, 48.dp).clip(HiveCellShape)
                        .background(if (layer.selected) HiveSelected else HiveRaised)
                        .border(1.dp, if (layer.selected) HiveGold else HiveLine, HiveCellShape)
                        .clickable { onSelect(layer.id) }
                        .semantics { contentDescription = "Frame ${index + 1}"; selected = layer.selected },
                        contentAlignment = Alignment.Center) {
                        Column(horizontalAlignment = Alignment.CenterHorizontally) {
                            Text("${index + 1}", color = HiveText, fontWeight = FontWeight.SemiBold, fontSize = 13.sp)
                            Text(if (layer.tileCount > 0) "●" else "○", color = HiveMuted, fontSize = 9.sp)
                        }
                    }
                }
            }
            if (notice != null) Text(notice, color = HiveGold, fontSize = 10.sp)
        }
    }
}

@Composable
private fun FlipbookAction(label: String, onClick: () -> Unit, isSelected: Boolean? = null) {
    Box(Modifier.heightIn(min = 44.dp).clip(HiveCellShape)
        .background(if (isSelected == true) HiveSelected else HiveRaised)
        .clickable(onClick = onClick)
        .semantics { if (isSelected != null) selected = isSelected }
        .padding(horizontal = 8.dp), contentAlignment = Alignment.Center) {
        Text(label, color = HiveText, fontSize = 12.sp)
    }
}
