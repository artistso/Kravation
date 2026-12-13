package com.artistso.kravation.studio

import com.artistso.kravation.bridge.LayerSnapshot
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Assert.assertFalse
import org.junit.Test

class LayerFlipbookTest {
    private fun layer(id: Int, selected: Boolean = false, visible: Boolean = true) = LayerSnapshot(
        id = id, visible = visible, alphaLock = false, clippingMask = false,
        selected = selected, blendMode = 0, opacity = 1f, tileCount = 0,
    )

    @Test fun largeCanvasesDoNotShowPartiallyCompositedFrames() {
        assertTrue(flipbookSupportsCanvas(2048, 3072))
        assertFalse(flipbookSupportsCanvas(2049, 3072))
        assertFalse(flipbookSupportsCanvas(0, 100))
        assertFalse(flipbookSupportsCanvas(Int.MAX_VALUE, Int.MAX_VALUE))
    }

    @Test fun timelineUsesBottomToTopOrderAndWraps() {
        val layers = listOf(layer(3), layer(2, selected = true, visible = false), layer(1))
        assertEquals(listOf(1, 2, 3), flipbookFrames(layers).map { it.id })
        assertEquals(3, nextFlipbookFrame(layers))
        assertEquals(1, nextFlipbookFrame(listOf(layer(3, selected = true), layer(2), layer(1))))
        assertNull(nextFlipbookFrame(emptyList()))
    }
}
