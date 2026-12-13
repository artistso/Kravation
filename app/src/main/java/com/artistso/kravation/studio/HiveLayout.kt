package com.artistso.kravation.studio

import kotlin.math.abs
import kotlin.math.max
import kotlin.math.min

/** Coordinates are in pixels relative to the full studio; bounds already include system insets. */
internal data class HiveBounds(val left: Float, val top: Float, val right: Float, val bottom: Float) {
    val width get() = (right - left).coerceAtLeast(0f)
    val height get() = (bottom - top).coerceAtLeast(0f)
}

internal data class HivePanelPlacement(val x: Float, val y: Float, val width: Float, val maxHeight: Float)

internal fun clampHiveCenter(value: Float, low: Float, high: Float, radius: Float): Float {
    val effectiveRadius = radius.coerceAtMost((high - low).coerceAtLeast(0f) / 2f)
    return value.coerceIn(low + effectiveRadius, high - effectiveRadius)
}

/** Prefer a full-height panel beside the collapsed Hive. Stack on narrow screens. */
internal fun placeHivePanel(bounds: HiveBounds, cx: Float, cy: Float, hiveHalfWidth: Float,
                            hiveHalfHeight: Float, desiredWidth: Float, minSideWidth: Float,
                            gap: Float): HivePanelPlacement {
    val leftSpace = (cx - hiveHalfWidth - gap - bounds.left).coerceAtLeast(0f)
    val rightSpace = (bounds.right - cx - hiveHalfWidth - gap).coerceAtLeast(0f)
    if (max(leftSpace, rightSpace) >= minSideWidth) {
        val useRight = rightSpace >= leftSpace
        val width = min(desiredWidth, if (useRight) rightSpace else leftSpace)
        val x = if (useRight) cx + hiveHalfWidth + gap else cx - hiveHalfWidth - gap - width
        return HivePanelPlacement(x, bounds.top, width, bounds.height)
    }
    val above = (cy - hiveHalfHeight - gap - bounds.top).coerceAtLeast(0f)
    val below = (bounds.bottom - cy - hiveHalfHeight - gap).coerceAtLeast(0f)
    val width = min(desiredWidth, bounds.width)
    val x = (cx - width / 2f).coerceIn(bounds.left, (bounds.right - width).coerceAtLeast(bounds.left))
    val space = max(above, below)
    // Extremely small windows cannot fit both; keep the panel usable with its own close action.
    if (space < minSideWidth * 0.5f) return HivePanelPlacement(x, bounds.top, width, bounds.height)
    return HivePanelPlacement(x, if (below >= above) cy + hiveHalfHeight + gap else bounds.top, width, space)
}

/** Flat-topped hexagon hit region, including its sloped corners. */
internal fun inHiveCell(dx: Float, dy: Float, width: Float, height: Float): Boolean =
    width > 0f && height > 0f && abs(dy) <= height / 2f &&
        abs(dx) <= width / 2f - abs(dy) * width / (2f * height)

/** Reconnect at the hub or the original cell slot. */
internal fun shouldReconnect(x: Float, y: Float, hubX: Float, hubY: Float,
                             slotX: Float, slotY: Float, radius: Float): Boolean =
    kotlin.math.hypot(x - hubX, y - hubY) <= radius || kotlin.math.hypot(x - slotX, y - slotY) <= radius

internal data class HivePoint(val x: Float, val y: Float)

/** Centers of the two staggered columns in a five-node comb, in local pixels. */
internal fun quickCellCenter(index: Int, toRight: Boolean, width: Float, height: Float): HivePoint {
    require(index in 0..4)
    val firstColumn = index < 2
    val xFactor = if (toRight == firstColumn) 0.5f else 1.25f
    val yFactor = if (firstColumn) 1f + index else 0.5f + (index - 2)
    return HivePoint(width * xFactor, height * yFactor)
}

internal fun expandedQuickCellCenter(index: Int, toRight: Boolean, width: Float, height: Float): HivePoint {
    require(index in 0..9)
    val point = quickCellCenter(index % 5, toRight, width, height)
    val shift = if ((toRight && index >= 5) || (!toRight && index < 5)) width * 1.5f else 0f
    return HivePoint(point.x + shift, point.y)
}

internal fun canSpreadQuickComb(availableSide: Float, cellWidth: Float): Boolean =
    cellWidth > 0f && availableSide >= cellWidth * 3.5f
