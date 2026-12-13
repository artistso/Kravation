package com.artistso.kravation.studio

/** Saved brush settings. Color and tool selection are intentionally independent. */
data class BrushSlot(
    val size: Float,
    val opacity: Float,
    val spacing: Float,
    val hardness: Float,
    val pressure: Float,
    val shape: Int,
    val grain: Int,
    val grainScale: Float,
    val grainBlend: Float,
    val followsAngle: Boolean,
) {
    fun encode(): String = listOf(
        "1", size, opacity, spacing, hardness, pressure, shape, grain,
        grainScale, grainBlend, if (followsAngle) 1 else 0,
    ).joinToString("|")

    companion object {
        fun decode(encoded: String?): BrushSlot? {
            val p = encoded?.split('|') ?: return null
            if (p.size != 11 || p[0] != "1") return null
            val size = p[1].toFloatOrNull() ?: return null
            val opacity = p[2].toFloatOrNull() ?: return null
            val spacing = p[3].toFloatOrNull() ?: return null
            val hardness = p[4].toFloatOrNull() ?: return null
            val pressure = p[5].toFloatOrNull() ?: return null
            val shape = p[6].toIntOrNull() ?: return null
            val grain = p[7].toIntOrNull() ?: return null
            val grainScale = p[8].toFloatOrNull() ?: return null
            val grainBlend = p[9].toFloatOrNull() ?: return null
            if (size !in 0.5f..256f || opacity !in 0.02f..1f ||
                spacing !in 0.02f..0.4f || hardness !in 0f..1f || pressure !in 0f..1f ||
                shape !in 0..2 || grain !in 0..1 || grainScale !in 0.2f..4f ||
                grainBlend !in 0f..1f || p[10] !in listOf("0", "1")) return null
            return BrushSlot(size, opacity, spacing, hardness, pressure, shape, grain, grainScale, grainBlend, p[10] == "1")
        }
    }
}
