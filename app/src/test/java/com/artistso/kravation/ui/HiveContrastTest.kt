package com.artistso.kravation.ui

import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.compositeOver
import androidx.compose.ui.graphics.luminance
import org.junit.Assert.assertTrue
import org.junit.Test

class HiveContrastTest {
    private fun ratio(a: Color, b: Color): Float {
        val l1 = a.luminance()
        val l2 = b.luminance()
        return (maxOf(l1, l2) + 0.05f) / (minOf(l1, l2) + 0.05f)
    }

    @Test fun panelTextRemainsLegibleEvenOverWhiteArtwork() {
        listOf(HiveSurface, HivePanelTop).forEach { surface ->
            val panel = surface.compositeOver(Color.White)
            assertTrue(ratio(HiveText, panel) >= 4.5f)
            assertTrue(ratio(HiveMuted, panel) >= 4.5f)
            assertTrue(ratio(HiveGold, panel) >= 4.5f)
        }
    }

    @Test fun controlsUseReadableForegrounds() {
        assertTrue(ratio(HiveText, HiveRaised) >= 4.5f)
        assertTrue(ratio(HiveText, HiveSelected) >= 4.5f)
        assertTrue(ratio(HiveOnGold, HiveGold) >= 4.5f)
    }
}
