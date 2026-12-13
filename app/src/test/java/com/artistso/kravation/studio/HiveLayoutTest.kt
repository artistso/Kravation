package com.artistso.kravation.studio

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Assert.assertFalse
import org.junit.Test

class HiveLayoutTest {
    private val bounds = HiveBounds(10f, 20f, 390f, 780f)

    @Test fun hexHitRegionExcludesCutCorners() {
        assertTrue(inHiveCell(0f, 0f, 66f, 58f))
        assertTrue(inHiveCell(16f, 28f, 66f, 58f))
        assertFalse(inHiveCell(32f, 28f, 66f, 58f))
        assertFalse(inHiveCell(0f, 30f, 66f, 58f))
        assertFalse(inHiveCell(0f, 0f, 0f, 58f))
    }

    @Test fun centerClampsToSafeBoundsIncludingOversizedHive() {
        assertEquals(43f, clampHiveCenter(-10f, 10f, 390f, 33f), 0.001f)
        assertEquals(357f, clampHiveCenter(1000f, 10f, 390f, 33f), 0.001f)
        assertEquals(200f, clampHiveCenter(0f, 10f, 390f, 500f), 0.001f)
    }

    @Test fun reconnectsNearHubOrOriginalSlotButNotElsewhere() {
        assertTrue(shouldReconnect(102f, 98f, 100f, 100f, 150f, 130f, 15f))
        assertTrue(shouldReconnect(151f, 131f, 100f, 100f, 150f, 130f, 15f))
        assertFalse(shouldReconnect(300f, 400f, 100f, 100f, 150f, 130f, 15f))
    }

    @Test fun phonePanelsStackWithoutCoveringHive() {
        val p = placeHivePanel(bounds, 200f, 400f, 33f, 29f, 280f, 220f, 8f)
        assertTrue(p.y >= 437f || p.y + p.maxHeight <= 363f)
        assertTrue(p.x >= bounds.left && p.x + p.width <= bounds.right)
        assertTrue(p.y >= bounds.top && p.y + p.maxHeight <= bounds.bottom)
    }

    @Test fun tabletPanelFitsOnAvailableSide() {
        val p = placeHivePanel(HiveBounds(20f, 30f, 1180f, 770f), 80f, 400f, 33f, 29f, 280f, 220f, 8f)
        assertEquals(121f, p.x, 0.001f)
        assertEquals(280f, p.width, 0.001f)
        assertEquals(740f, p.maxHeight, 0.001f)
    }

    @Test fun veryShortWindowUsesFullAvailableHeight() {
        val small = HiveBounds(0f, 0f, 200f, 160f)
        val p = placeHivePanel(small, 100f, 80f, 33f, 29f, 280f, 220f, 8f)
        assertEquals(160f, p.maxHeight, 0.001f)
        assertEquals(200f, p.width, 0.001f)
    }
}
