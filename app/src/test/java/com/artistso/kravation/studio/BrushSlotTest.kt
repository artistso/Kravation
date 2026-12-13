package com.artistso.kravation.studio

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class BrushSlotTest {
    @Test fun roundTrip() {
        val brush = BrushSlot(28.5f, 0.75f, 0.1f, 0.4f, 0.8f, 2, 1, 1.5f, 0.3f, true)
        assertEquals(brush, BrushSlot.decode(brush.encode()))
    }

    @Test fun loadingOrApplyingPresetKeepsActiveToolAndColor() {
        val eraser = CanvasUiState(tool = StudioTool.Eraser)
        val afterSlot = eraser.withBrushSlot(eraser.brushSlot())
        val afterPreset = eraser.withPreset(CanvasUiState.presets[1])
        assertEquals(StudioTool.Eraser, afterSlot.tool)
        assertEquals(StudioTool.Eraser, afterPreset.tool)
        assertEquals(eraser.color, afterSlot.color)
        assertEquals(eraser.color, afterPreset.color)
        assertEquals(CanvasUiState.presets[1].name, afterPreset.presetName)
    }

    @Test fun colorPreviewCanLeaveRecentHistoryUntouched() {
        val start = CanvasUiState()
        val color = androidx.compose.ui.graphics.Color.Red
        val preview = start.copy(color = color)
        assertEquals(start.recentColors, preview.recentColors)
        assertEquals(color, preview.withColor(color).recentColors.first())
    }

    @Test fun rejectsBadValues() {
        assertNull(BrushSlot.decode(null))
        assertNull(BrushSlot.decode("1|NaN|1|0.1|0.5|0.5|0|0|1|0|1"))
        assertNull(BrushSlot.decode("1|18|1|0.1|0.5|0.5|3|0|1|0|1"))
        assertNull(BrushSlot.decode("2|18|1|0.1|0.5|0.5|0|0|1|0|1"))
        assertNull(BrushSlot.decode("1|18|1|0.1|0.5|0.5|0|0|1|0|true"))
    }
}
