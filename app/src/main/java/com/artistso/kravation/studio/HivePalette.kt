package com.artistso.kravation.studio

import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.scaleIn
import androidx.compose.animation.scaleOut
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.size
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.AutoAwesome
import androidx.compose.material.icons.outlined.Brush
import androidx.compose.material.icons.outlined.FormatColorReset
import androidx.compose.material.icons.outlined.Layers
import androidx.compose.material.icons.outlined.Palette
import androidx.compose.material.icons.outlined.Settings
import androidx.compose.material3.Icon
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.onClick
import androidx.compose.ui.semantics.role
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.artistso.kravation.ui.HiveCellShape
import com.artistso.kravation.ui.HiveGold
import com.artistso.kravation.ui.HiveLine
import com.artistso.kravation.ui.HiveSurface
import com.artistso.kravation.ui.HiveText
import kotlin.math.abs
import kotlin.math.roundToInt

enum class HiveChoice { Brush, Eraser, Color, Layers, Effects, Actions }

private data class HiveItem(val choice: HiveChoice, val label: String, val icon: ImageVector, val x: Float, val y: Float)
private val hiveItems = listOf(
    HiveItem(HiveChoice.Brush, "Brush", Icons.Outlined.Brush, -0.75f, -0.5f),
    HiveItem(HiveChoice.Color, "Color", Icons.Outlined.Palette, 0f, -1f),
    HiveItem(HiveChoice.Layers, "Layers", Icons.Outlined.Layers, 0.75f, -0.5f),
    HiveItem(HiveChoice.Eraser, "Eraser", Icons.Outlined.FormatColorReset, -0.75f, 0.5f),
    HiveItem(HiveChoice.Effects, "Effects", Icons.Outlined.AutoAwesome, 0f, 1f),
    HiveItem(HiveChoice.Actions, "Actions", Icons.Outlined.Settings, 0.75f, 0.5f),
)

/** Hit testing follows the actual hexagons, not their overlapping bounding boxes. */
private fun inCell(dx: Float, dy: Float, w: Float, h: Float): Boolean =
    abs(dy) <= h / 2f && abs(dx) <= w / 2f - abs(dy) * w / (2f * h)

@Composable
fun HivePalette(
    centerX: Float, centerY: Float, cellWidthPx: Float, cellHeightPx: Float,
    expanded: Boolean, color: Color, brushSelected: Boolean, eraserSelected: Boolean,
    onToggle: () -> Unit, onMove: (Float, Float) -> Unit, onMoveEnd: () -> Unit,
    onChoose: (HiveChoice) -> Unit,
) {
    val toggle by rememberUpdatedState(onToggle)
    val move by rememberUpdatedState(onMove)
    val moveEnd by rememberUpdatedState(onMoveEnd)
    val choose by rememberUpdatedState(onChoose)
    val width = if (expanded) 165.dp else 66.dp
    val height = if (expanded) 174.dp else 58.dp
    val localCenter = if (expanded) Offset(cellWidthPx * 1.25f, cellHeightPx * 1.5f)
                      else Offset(cellWidthPx / 2f, cellHeightPx / 2f)
    fun findCell(position: Offset): HiveChoice? = if (!expanded) null else hiveItems.firstOrNull { item ->
        inCell(position.x - localCenter.x - item.x * cellWidthPx,
            position.y - localCenter.y - item.y * cellHeightPx, cellWidthPx, cellHeightPx)
    }?.choice
    fun isCenter(position: Offset) = inCell(position.x - localCenter.x, position.y - localCenter.y, cellWidthPx, cellHeightPx)

    Box(
        modifier = Modifier.offset { IntOffset((centerX - localCenter.x).roundToInt(), (centerY - localCenter.y).roundToInt()) }
            .size(width, height)
            .pointerInput(expanded, cellWidthPx, cellHeightPx) {
                detectTapGestures { position ->
                    if (isCenter(position)) toggle() else findCell(position)?.let { choose(it) }
                }
            }
            .pointerInput(expanded, cellWidthPx, cellHeightPx) {
                var draggingHive = false
                detectDragGestures(
                    onDragStart = { draggingHive = isCenter(it) },
                    onDragEnd = { if (draggingHive) moveEnd(); draggingHive = false },
                    onDragCancel = { if (draggingHive) moveEnd(); draggingHive = false },
                ) { change, amount ->
                    if (draggingHive) { move(amount.x, amount.y); change.consume() }
                }
            },
    ) {
        hiveItems.forEach { item ->
            AnimatedVisibility(
                visible = expanded,
                enter = fadeIn() + scaleIn(initialScale = 0.8f),
                exit = fadeOut() + scaleOut(targetScale = 0.8f),
                modifier = Modifier.offset {
                    IntOffset((localCenter.x + item.x * cellWidthPx - cellWidthPx / 2f).roundToInt(),
                        (localCenter.y + item.y * cellHeightPx - cellHeightPx / 2f).roundToInt())
                },
            ) {
                HiveCell(item.label, item.icon,
                    selected = (item.choice == HiveChoice.Brush && brushSelected) || (item.choice == HiveChoice.Eraser && eraserSelected),
                    swatch = if (item.choice == HiveChoice.Color) color else null,
                    onClick = { choose(item.choice) })
            }
        }
        Box(
            modifier = Modifier.offset { IntOffset((localCenter.x - cellWidthPx / 2f).roundToInt(), (localCenter.y - cellHeightPx / 2f).roundToInt()) }
                .size(66.dp, 58.dp).clip(HiveCellShape).background(HiveGold).border(1.dp, HiveText, HiveCellShape)
                .semantics { contentDescription = if (expanded) "Collapse palette" else "Expand palette"; role = Role.Button; onClick { toggle(); true } },
            contentAlignment = Alignment.Center,
        ) {
            Text(if (expanded) "×" else "K", color = Color(0xFF241A0A), fontSize = if (expanded) 27.sp else 22.sp,
                fontWeight = FontWeight.Black, lineHeight = 28.sp)
        }
    }
}

@Composable
private fun HiveCell(label: String, icon: ImageVector, selected: Boolean, swatch: Color?, onClick: () -> Unit) {
    Box(
        modifier = Modifier.size(66.dp, 58.dp).clip(HiveCellShape)
            .background(if (selected) Color(0xFF5A4520) else HiveSurface)
            .border(1.dp, if (selected) HiveGold else HiveLine, HiveCellShape)
            .semantics { contentDescription = label; role = Role.Button; onClick { onClick(); true } },
        contentAlignment = Alignment.Center,
    ) {
        Column(horizontalAlignment = Alignment.CenterHorizontally) {
            Icon(icon, contentDescription = null, tint = swatch ?: if (selected) HiveGold else HiveText, modifier = Modifier.size(18.dp))
            Text(label, color = HiveText, fontSize = 9.sp, lineHeight = 11.sp, fontWeight = FontWeight.Medium)
        }
    }
}
