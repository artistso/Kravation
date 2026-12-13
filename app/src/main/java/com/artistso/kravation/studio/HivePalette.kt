package com.artistso.kravation.studio

import android.animation.ValueAnimator

import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.animateColorAsState
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.scaleIn
import androidx.compose.animation.scaleOut
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.CircleShape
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
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.input.pointer.positionChange
import androidx.compose.ui.semantics.CustomAccessibilityAction
import androidx.compose.ui.semantics.customActions
import androidx.compose.ui.semantics.selected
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
import com.artistso.kravation.ui.HiveText
import com.artistso.kravation.ui.HiveGoldBrush
import com.artistso.kravation.ui.HiveOnGold
import com.artistso.kravation.ui.HiveRaised
import com.artistso.kravation.ui.HiveSelected
import kotlin.math.roundToInt
import kotlin.math.hypot
import kotlin.math.cos
import kotlin.math.sin

enum class HiveChoice { Brush, Eraser, Color, Layers, Effects, Actions }

internal data class HiveItem(val choice: HiveChoice, val label: String, val icon: ImageVector, val x: Float, val y: Float)
internal val hiveItems = listOf(
    HiveItem(HiveChoice.Brush, "Brush", Icons.Outlined.Brush, -0.75f, -0.5f),
    HiveItem(HiveChoice.Color, "Color", Icons.Outlined.Palette, 0f, -1f),
    HiveItem(HiveChoice.Layers, "Layers", Icons.Outlined.Layers, 0.75f, -0.5f),
    HiveItem(HiveChoice.Eraser, "Eraser", Icons.Outlined.FormatColorReset, -0.75f, 0.5f),
    HiveItem(HiveChoice.Effects, "Effects", Icons.Outlined.AutoAwesome, 0f, 1f),
    HiveItem(HiveChoice.Actions, "Actions", Icons.Outlined.Settings, 0.75f, 0.5f),
)

internal fun hiveTint(choice: HiveChoice): Color = when (choice) {
    HiveChoice.Brush -> Color(0xFFFFC857)
    HiveChoice.Eraser -> Color(0xFFFFA781)
    HiveChoice.Color -> Color(0xFFEAAEE5)
    HiveChoice.Layers -> Color(0xFF90D5CA)
    HiveChoice.Effects -> Color(0xFFBEB6FF)
    HiveChoice.Actions -> Color(0xFFAFCCFF)
}

@Composable
fun HivePalette(
    centerX: Float, centerY: Float, cellWidthPx: Float, cellHeightPx: Float,
    expanded: Boolean, color: Color, brushSelected: Boolean, eraserSelected: Boolean,
    detached: Set<HiveChoice>, touchEffects: Boolean, onDetach: (HiveChoice, Float, Float) -> Unit,
    onToggle: () -> Unit, onMove: (Float, Float) -> Unit, onMoveEnd: () -> Unit,
    onChoose: (HiveChoice) -> Unit,
) {
    val toggle by rememberUpdatedState(onToggle)
    val move by rememberUpdatedState(onMove)
    val moveEnd by rememberUpdatedState(onMoveEnd)
    val choose by rememberUpdatedState(onChoose)
    val detach by rememberUpdatedState(onDetach)
    var detachedDrag by remember { mutableStateOf(Offset.Zero) }
    var pressedTarget by remember { mutableStateOf<String?>(null) }
    val width = if (expanded) 165.dp else 66.dp
    val height = if (expanded) 174.dp else 58.dp
    val localCenter = if (expanded) Offset(cellWidthPx * 1.25f, cellHeightPx * 1.5f)
                      else Offset(cellWidthPx / 2f, cellHeightPx / 2f)
    fun findCell(position: Offset): HiveChoice? = if (!expanded) null else hiveItems.firstOrNull { item ->
        item.choice !in detached && inHiveCell(position.x - localCenter.x - item.x * cellWidthPx,
            position.y - localCenter.y - item.y * cellHeightPx, cellWidthPx, cellHeightPx)
    }?.choice
    fun isCenter(position: Offset) = inHiveCell(position.x - localCenter.x, position.y - localCenter.y, cellWidthPx, cellHeightPx)

    Box(
        modifier = Modifier.offset { IntOffset((centerX - localCenter.x).roundToInt(), (centerY - localCenter.y).roundToInt()) }
            .size(width, height)
            .pointerInput(expanded, cellWidthPx, cellHeightPx, detached) {
                awaitEachGesture {
                    val down = awaitFirstDown(requireUnconsumed = false)
                    val start = down.position
                    val center = isCenter(start)
                    val choice = if (center) null else findCell(start)
                    pressedTarget = if (center) "center" else choice?.name
                    try {
                        down.consume()
                        var moved = false
                        var cancelled = false
                        var total = Offset.Zero
                        var dragging = false
                        do {
                            val event = awaitPointerEvent()
                            val change = event.changes.firstOrNull { it.id == down.id }
                            if (event.changes.any { it.id != down.id && it.pressed }) cancelled = true
                            if (change == null || change.isConsumed) {
                                cancelled = true
                                break
                            }
                            val delta = change.positionChange()
                            total += delta
                            if (!moved && hypot(total.x, total.y) > viewConfiguration.touchSlop) {
                                moved = true
                                pressedTarget = if (!center && choice != null) "drag:${choice.name}" else null
                                if ((center || choice != null) && !cancelled) {
                                    dragging = true
                                    if (center) move(total.x, total.y) else detachedDrag = total
                                }
                            } else if (dragging && !cancelled) {
                                if (center) move(delta.x, delta.y) else detachedDrag = total
                            }
                            change.consume()
                        } while (change.pressed)
                        if (dragging && center) moveEnd()
                        if (dragging && !center && !cancelled && choice != null) detach(choice, total.x, total.y)
                        if (!moved && !cancelled) {
                            if (center) toggle() else choice?.let { choose(it) }
                        }
                    } finally {
                        pressedTarget = null
                        detachedDrag = Offset.Zero
                    }
                }
            },
    ) {
        hiveItems.forEach { item ->
            AnimatedVisibility(
                visible = expanded && item.choice !in detached,
                enter = fadeIn() + scaleIn(initialScale = 0.8f),
                exit = fadeOut() + scaleOut(targetScale = 0.8f),
                modifier = Modifier.offset {
                    IntOffset((localCenter.x + item.x * cellWidthPx - cellWidthPx / 2f + if (pressedTarget == "drag:${item.choice.name}") detachedDrag.x else 0f).roundToInt(),
                        (localCenter.y + item.y * cellHeightPx - cellHeightPx / 2f + if (pressedTarget == "drag:${item.choice.name}") detachedDrag.y else 0f).roundToInt())
                },
            ) {
                HiveCell(item.label, item.icon,
                    selected = (item.choice == HiveChoice.Brush && brushSelected) || (item.choice == HiveChoice.Eraser && eraserSelected),
                    swatch = if (item.choice == HiveChoice.Color) color else null,
                    pressed = pressedTarget == item.choice.name || pressedTarget == "drag:${item.choice.name}",
                    tint = hiveTint(item.choice),
                    touchEffects = touchEffects,
                    actions = listOf(CustomAccessibilityAction("Detach ${item.label}") { detach(item.choice, cellWidthPx * 1.5f, 0f); true }),
                    onClick = { choose(item.choice) })
            }
        }
        Box(
            modifier = Modifier.offset { IntOffset((localCenter.x - cellWidthPx / 2f).roundToInt(), (localCenter.y - cellHeightPx / 2f).roundToInt()) }
                .size(66.dp, 58.dp).clip(HiveCellShape).background(HiveGoldBrush)
                .background(if (pressedTarget == "center") Color(0x35261C0D) else Color.Transparent)
                .border(1.dp, HiveText.copy(alpha = 0.85f), HiveCellShape)
                .semantics {
                    contentDescription = if (expanded) "Collapse palette" else "Expand palette"
                    role = Role.Button
                    onClick { toggle(); true }
                    val step = cellHeightPx
                    customActions = listOf(
                        CustomAccessibilityAction("Move left") { move(-step, 0f); moveEnd(); true },
                        CustomAccessibilityAction("Move right") { move(step, 0f); moveEnd(); true },
                        CustomAccessibilityAction("Move up") { move(0f, -step); moveEnd(); true },
                        CustomAccessibilityAction("Move down") { move(0f, step); moveEnd(); true },
                    )
                },
            contentAlignment = Alignment.Center,
        ) {
            HiveTouchFeedback(pressedTarget == "center", HiveOnGold, touchEffects)
            Text(if (expanded) "×" else "K", color = HiveOnGold, fontSize = if (expanded) 27.sp else 22.sp,
                fontWeight = FontWeight.Black, lineHeight = 28.sp)
        }
    }
}

@Composable
internal fun HiveCell(label: String, icon: ImageVector, selected: Boolean, swatch: Color?, pressed: Boolean,
                      tint: Color, actions: List<CustomAccessibilityAction> = emptyList(), touchEffects: Boolean = true, onClick: () -> Unit) {
    val fill by animateColorAsState(
        targetValue = if (pressed) Color(0xFF765922) else if (selected) HiveSelected else HiveRaised,
        animationSpec = tween(120), label = "hive cell fill",
    )
    val outline by animateColorAsState(
        targetValue = if (pressed || selected) tint else tint.copy(alpha = 0.65f),
        animationSpec = tween(120), label = "hive cell outline",
    )
    Box(
        modifier = Modifier.size(66.dp, 58.dp).clip(HiveCellShape)
            .background(fill)
            .border(1.dp, outline, HiveCellShape)
            .semantics { contentDescription = label; role = Role.Button; this.selected = selected; customActions = actions; onClick { onClick(); true } },
        contentAlignment = Alignment.Center,
    ) {
        HiveTouchFeedback(pressed, tint, touchEffects)
        Column(horizontalAlignment = Alignment.CenterHorizontally) {
            Icon(icon, contentDescription = null, tint = tint, modifier = Modifier.size(18.dp))
            Text(label, color = HiveText, fontSize = 10.sp, lineHeight = 12.sp, fontWeight = FontWeight.SemiBold, maxLines = 1)
        }
        if (swatch != null) {
            Box(Modifier.align(Alignment.TopEnd).offset(x = (-13).dp, y = 8.dp)
                .size(9.dp).clip(CircleShape).background(swatch)
                .border(1.dp, HiveText, CircleShape))
        }
    }
}

/** A bounded, finite accent drawn only inside the control, never on the artwork. */
@Composable
private fun HiveTouchFeedback(pressed: Boolean, tint: Color, enabled: Boolean) {
    // Compose animations honor the system duration scale; also omit decorative marks at zero scale.
    val animate = remember(pressed, enabled) { enabled && ValueAnimator.areAnimatorsEnabled() }
    val progress by animateFloatAsState(if (pressed && animate) 1f else 0f,
        animationSpec = tween(220), label = "hive touch burst")
    if (animate && progress > 0f) Canvas(Modifier.size(46.dp)) {
        val radius = size.minDimension * (0.23f + 0.19f * progress)
        drawCircle(tint.copy(alpha = 0.48f * progress), radius = radius, style = Stroke(1.25.dp.toPx()))
        for (i in 0 until 6) {
            val angle = (i * Math.PI / 3.0 + Math.PI / 6.0).toFloat()
            val distance = size.minDimension * (0.18f + 0.27f * progress)
            val point = Offset(center.x + cos(angle) * distance, center.y + sin(angle) * distance)
            drawCircle(tint.copy(alpha = 0.7f * progress * (1f - 0.45f * progress)),
                radius = 1.25.dp.toPx(), center = point)
        }
    }
}
