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
    @Test fun playbackUsesMonotonicElapsedTimeAndWraps() {
        assertEquals(1, flipbookFrameAt(1, 4, 0, 6))
        assertEquals(1, flipbookFrameAt(1, 4, 166, 6))
        assertEquals(2, flipbookFrameAt(1, 4, 167, 6))
        assertEquals(3, flipbookFrameAt(1, 4, 1000, 6))
        assertEquals(1, flipbookFrameAt(1, 4, 10_000, 12))
        assertEquals(0, flipbookFrameAt(1, 4, 125, 24))
        assertEquals(0, flipbookFrameAt(1, 4, Long.MAX_VALUE, 24))
        assertNull(flipbookFrameAt(0, 0, 0, 6))
        assertNull(flipbookFrameAt(-1, 4, 0, 6))
        assertNull(flipbookFrameAt(0, 4, -1, 6))
        assertNull(flipbookFrameAt(0, 4, 0, 25))
    }

}
