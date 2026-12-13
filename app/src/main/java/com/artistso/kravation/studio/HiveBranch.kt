package com.artistso.kravation.studio

/** A small navigable tree; detailed panels remain the source for the full tool set. */
internal enum class HiveBranch {
    Root, More, Presets, Tips, Grain, LayerFlags;

    fun parent(): HiveBranch? = when (this) {
        Root -> null
        More -> Root
        Presets, Tips, Grain, LayerFlags -> More
    }
}
