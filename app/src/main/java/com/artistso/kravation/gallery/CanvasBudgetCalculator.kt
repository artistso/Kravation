package com.artistso.kravation.gallery

import kotlin.math.roundToInt

enum class DimensionUnit(val label: String) {
    PX("px"),
    IN("in"),
    CM("cm"),
    MM("mm"),
}

/**
 * Worst-case RGBA16F layer budget. Each pixel is 8 bytes. The usable pool is
 * 35% of physical RAM, clamped so tiny and very large devices stay bounded.
 */
object CanvasBudgetCalculator {
    const val BYTES_PER_PIXEL = 8L
    const val MIN_BUDGET_BYTES = 32L * 1024L * 1024L
    const val MAX_BUDGET_BYTES = 6L * 1024L * 1024L * 1024L
    const val MAX_LAYERS = 128
    const val MAX_CANVAS_PX = 8192

    fun tileBudgetBytes(totalMemBytes: Long): Long {
        if (totalMemBytes <= 0L) return MIN_BUDGET_BYTES
        val raw = totalMemBytes * 35L / 100L
        return raw.coerceIn(MIN_BUDGET_BYTES, MAX_BUDGET_BYTES)
    }

    fun layerBytes(widthPx: Int, heightPx: Int): Long {
        if (widthPx <= 0 || heightPx <= 0) return 0L
        return widthPx.toLong() * heightPx.toLong() * BYTES_PER_PIXEL
    }

    fun rawMaxLayers(totalMemBytes: Long, widthPx: Int, heightPx: Int): Int {
        val perLayer = layerBytes(widthPx, heightPx)
        if (perLayer <= 0L) return 1
        return (tileBudgetBytes(totalMemBytes) / perLayer).toInt()
    }

    fun maxLayers(totalMemBytes: Long, widthPx: Int, heightPx: Int): Int {
        return rawMaxLayers(totalMemBytes, widthPx, heightPx).coerceIn(1, MAX_LAYERS)
    }

    fun toPixels(value: Double, unit: DimensionUnit, dpi: Double): Int {
        if (!value.isFinite() || value <= 0.0 || !dpi.isFinite() || dpi <= 0.0) return 1
        val pixels = when (unit) {
            DimensionUnit.PX -> value
            DimensionUnit.IN -> value * dpi
            DimensionUnit.CM -> value / 2.54 * dpi
            DimensionUnit.MM -> value / 25.4 * dpi
        }
        if (!pixels.isFinite()) return 1
        return pixels.roundToInt().coerceIn(1, MAX_CANVAS_PX)
    }
}
