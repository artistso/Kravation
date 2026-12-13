package com.artistso.kravation.studio

object StudioMetrics {
    const val FILL_MIN = 0.01f
    const val FILL_MAX = 0.95f
    const val DWELL_MS = 400L
    const val DWELL_PX = 2.5f
    const val ASSIST_LOCK_PX = 18f

    fun clampFill(threshold: Float): Float = threshold.coerceIn(FILL_MIN, FILL_MAX)

    fun thresholdFromDrag(start: Float, dxPx: Float, travelPx: Float): Float {
        val span = if (travelPx < 1f) 420f else travelPx
        return clampFill(start + dxPx / span)
    }

    fun lockDistanceCanvasPx(zoom: Float): Float {
        val scale = zoom.coerceAtLeast(0.05f)
        return ASSIST_LOCK_PX / scale
    }
}
