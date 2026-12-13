package com.artistso.kravation.studio

import android.animation.ValueAnimator
import androidx.compose.animation.core.Animatable
import androidx.compose.animation.core.tween

import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.size
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.semantics.CustomAccessibilityAction
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.dp
import kotlin.math.roundToInt

internal data class HiveQuickAction(val label: String, val icon: ImageVector,
                                    val selected: Boolean = false, val swatch: Color? = null,
                                    val onClick: () -> Unit)

@Composable
internal fun DetachedHiveCell(item: HiveItem, x: Float, y: Float, widthPx: Float, heightPx: Float,
                              selected: Boolean, swatch: Color?, touchEffects: Boolean, onChoose: () -> Unit,
                              onMove: (Float, Float) -> Unit, onMoveEnd: () -> Unit, onAttach: () -> Unit) {
    val choose by rememberUpdatedState(onChoose)
    val move by rememberUpdatedState(onMove)
    val moveEnd by rememberUpdatedState(onMoveEnd)
    val attach by rememberUpdatedState(onAttach)
    var pressed by remember { mutableStateOf(false) }
    Box(Modifier.offset { IntOffset((x - widthPx / 2f).roundToInt(), (y - heightPx / 2f).roundToInt()) }
        .size(66.dp, 58.dp)
        .pointerInput(Unit) { detectTapGestures(onPress = { pressed = true; try { tryAwaitRelease() } finally { pressed = false } }, onTap = { choose() }) }
        .pointerInput(Unit) {
            detectDragGestures(onDragStart = { pressed = true }, onDragEnd = { pressed = false; moveEnd() },
                onDragCancel = { pressed = false; moveEnd() }) { change, amount ->
                move(amount.x, amount.y); change.consume()
            }
        }) {
        HiveCell(item.label, item.icon, selected, swatch, pressed, hiveTint(item.choice), listOf(
            CustomAccessibilityAction("Reconnect ${item.label}") { attach(); true },
            CustomAccessibilityAction("Move left") { move(-heightPx, 0f); moveEnd(); true },
            CustomAccessibilityAction("Move right") { move(heightPx, 0f); moveEnd(); true },
            CustomAccessibilityAction("Move up") { move(0f, -heightPx); moveEnd(); true },
            CustomAccessibilityAction("Move down") { move(0f, heightPx); moveEnd(); true },
        ), touchEffects = touchEffects, onClick = { choose() })
    }
}

/** Five hexagons form two staggered columns, sharing the flat-top honeycomb lattice. */
@Composable
internal fun HiveQuickMenu(anchorX: Float, anchorY: Float, widthPx: Float, heightPx: Float,
                           bounds: HiveBounds, tint: Color, rootItems: List<HiveQuickAction>, items: List<HiveQuickAction>,
                           touchEffects: Boolean, branch: HiveBranch) {
    var pressedIndex by remember { mutableStateOf<Int?>(null) }
    val branchAlpha = remember { Animatable(1f) }
    LaunchedEffect(branch, touchEffects) {
        if (touchEffects && ValueAnimator.areAnimatorsEnabled()) {
            branchAlpha.snapTo(0.65f)
            branchAlpha.animateTo(1f, tween(150))
        } else branchAlpha.snapTo(1f)
    }
    val toRight = bounds.right - anchorX >= anchorX - bounds.left
    val availableSide = if (toRight) bounds.right - anchorX else anchorX - bounds.left
    val twoCombs = branch != HiveBranch.Root && canSpreadQuickComb(availableSide, widthPx)
    val displayed = if (twoCombs) rootItems + items else items
    val actions by rememberUpdatedState(displayed)
    val menuWidth = widthPx * (if (twoCombs) 3.25f else 1.75f)
    val menuHeight = heightPx * 3f
    val desiredX = if (toRight) anchorX + widthPx * 0.25f else anchorX - widthPx * (if (twoCombs) 3.5f else 2f)
    val x = desiredX.coerceIn(bounds.left, (bounds.right - menuWidth).coerceAtLeast(bounds.left))
    val y = (anchorY - menuHeight / 2f).coerceIn(bounds.top, (bounds.bottom - menuHeight).coerceAtLeast(bounds.top))
    fun at(index: Int): Offset {
        val point = if (twoCombs) expandedQuickCellCenter(index, toRight, widthPx, heightPx)
                    else quickCellCenter(index, toRight, widthPx, heightPx)
        return Offset(point.x, point.y)
    }
    fun hit(p: Offset): Int? = actions.indices.firstOrNull { i ->
        val center = at(i)
        inHiveCell(p.x - center.x, p.y - center.y, widthPx, heightPx)
    }
    Box(Modifier.offset { IntOffset(x.roundToInt(), y.roundToInt()) }.size(if (twoCombs) 214.5.dp else 115.5.dp, 174.dp)
        .graphicsLayer { alpha = branchAlpha.value }
        .pointerInput(widthPx, heightPx, toRight, twoCombs) {
            detectTapGestures(
                onPress = { p -> pressedIndex = hit(p); try { tryAwaitRelease() } finally { pressedIndex = null } },
                onTap = { p -> hit(p)?.let { actions[it].onClick() } },
            )
        }) {
        displayed.forEachIndexed { index, action ->
            val center = at(index)
            Box(Modifier.offset { IntOffset((center.x - widthPx / 2f).roundToInt(), (center.y - heightPx / 2f).roundToInt()) }) {
                HiveCell(action.label, action.icon, action.selected, action.swatch, pressedIndex == index, tint,
                    touchEffects = touchEffects, onClick = action.onClick)
            }
        }
    }
}
