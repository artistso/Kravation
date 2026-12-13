package com.artistso.kravation.studio

import org.junit.Assert.assertEquals
import org.junit.Test

class ColorControlsTest {
    @Test fun hueWheelUsesClockwiseScreenCoordinates() {
        assertEquals(0f, hueFromPoint(100f, 50f, 100f, 100f), 0.001f)
        assertEquals(90f, hueFromPoint(50f, 100f, 100f, 100f), 0.001f)
        assertEquals(180f, hueFromPoint(0f, 50f, 100f, 100f), 0.001f)
        assertEquals(270f, hueFromPoint(50f, 0f, 100f, 100f), 0.001f)
    }

    @Test fun saturationAndBrightnessClampAtEdges() {
        assertEquals(0f to 1f, saturationValueFromPoint(-20f, -10f, 100f, 50f))
        assertEquals(1f to 0f, saturationValueFromPoint(150f, 70f, 100f, 50f))
        assertEquals(0.5f to 0.5f, saturationValueFromPoint(50f, 25f, 100f, 50f))
    }
}
