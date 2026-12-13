package com.artistso.kravation.input

/**
 * 2-finger undo and 3-finger redo both enter through this hook, as do the HUD buttons.
 * Phase 3 replaces the native replay behind [undo] and [redo] with the sparse-tile LZ4 stack.
 * The gesture and HUD call sites stay on this type.
 */
class StrokeHistoryHook(
    private val onUndo: () -> Unit,
    private val onRedo: () -> Unit,
) {
    fun undo() = onUndo()

    fun redo() = onRedo()
}
