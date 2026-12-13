package com.artistso.kravation.studio

import kotlin.math.atan2

/** Wheel angle follows Compose's sweep gradient: red at the right, clockwise on screen. */
internal fun hueFromPoint(x: Float, y: Float, width: Float, height: Float): Float {
    val angle = Math.toDegrees(atan2((y - height / 2f).toDouble(), (x - width / 2f).toDouble())).toFloat()
    return (angle + 360f) % 360f
}

internal fun saturationValueFromPoint(x: Float, y: Float, width: Float, height: Float): Pair<Float, Float> =
    (x / width.coerceAtLeast(1f)).coerceIn(0f, 1f) to (1f - y / height.coerceAtLeast(1f)).coerceIn(0f, 1f)
