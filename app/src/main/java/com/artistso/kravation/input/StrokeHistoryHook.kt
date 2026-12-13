package com.artistso.kravation.input

/**
 * 2-finger undo and 3-finger redo both enter through this hook, as do the HUD buttons.
 * Undo and redo call into the native sparse-tile LZ4 ring. Gesture and HUD call sites stay here.
 */
class StrokeHistoryHook(
    private val onUndo: () -> Unit,
    private val onRedo: () -> Unit,
) {
    fun undo() = onUndo()

    fun redo() = onRedo()
}
