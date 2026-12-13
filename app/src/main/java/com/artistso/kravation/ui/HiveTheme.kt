package com.artistso.kravation.ui

import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Outline
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.Shape
import androidx.compose.ui.unit.Density
import androidx.compose.ui.unit.LayoutDirection
import androidx.compose.ui.unit.dp
import kotlin.math.hypot
import kotlin.math.min

val HiveGold = Color(0xFFFFC857)
val HiveAmber = Color(0xFFCC912A)
val HiveInk = Color(0xFF111210)
val HiveSurface = Color(0xFA1C1E1B)
val HiveRaised = Color(0xFF292B26)
val HiveSelected = Color(0xFF57441F)
val HiveOnGold = Color(0xFF261C0D)
val HiveLine = Color(0x58D6AC56)
val HiveText = Color(0xFFFFF3D7)
val HiveMuted = Color(0xFFCCC0A8)

// Subtle material light, kept on chrome only; artwork is never tinted or patterned.
val HivePanelTop = Color(0xFA292A24)
val HivePanelBrush = Brush.verticalGradient(listOf(HivePanelTop, HiveSurface))
val HiveGalleryBrush = Brush.verticalGradient(listOf(Color(0xFF24231B), HiveInk, HiveInk))
val HiveGoldBrush = Brush.verticalGradient(listOf(Color(0xFFFFD981), HiveGold, Color(0xFFE5A931)))

/** A softly rounded, flat-topped honeycomb cell. */
object HiveCellShape : Shape {
    override fun createOutline(size: Size, layoutDirection: LayoutDirection, density: Density): Outline =
        roundedHex(size, size.width * 0.25f, with(density) { 3.dp.toPx() })
}

/** Beveled honeycomb panel with a larger usable interior for lists and sliders. */
object HivePanelShape : Shape {
    override fun createOutline(size: Size, layoutDirection: LayoutDirection, density: Density): Outline =
        roundedHex(size, min(size.width * 0.20f, with(density) { 18.dp.toPx() }), with(density) { 4.dp.toPx() })
}

private fun roundedHex(size: Size, cut: Float, radius: Float): Outline {
    val w = size.width
    val h = size.height
    val c = cut.coerceIn(0f, w / 2f)
    val points = arrayOf(
        floatArrayOf(c, 0f), floatArrayOf(w - c, 0f), floatArrayOf(w, h / 2f),
        floatArrayOf(w - c, h), floatArrayOf(c, h), floatArrayOf(0f, h / 2f),
    )
    fun toward(a: FloatArray, b: FloatArray): FloatArray {
        val dx = b[0] - a[0]
        val dy = b[1] - a[1]
        val length = hypot(dx, dy).coerceAtLeast(0.001f)
        val distance = min(radius, length * 0.25f)
        return floatArrayOf(a[0] + dx / length * distance, a[1] + dy / length * distance)
    }
    val path = Path()
    val start = toward(points[0], points[5])
    path.moveTo(start[0], start[1])
    for (i in points.indices) {
        val p = points[i]
        val end = toward(p, points[(i + 1) % points.size])
        path.quadraticTo(p[0], p[1], end[0], end[1])
        val next = points[(i + 1) % points.size]
        val beforeNext = toward(next, p)
        path.lineTo(beforeNext[0], beforeNext[1])
    }
    path.close()
    return Outline.Generic(path)
}
