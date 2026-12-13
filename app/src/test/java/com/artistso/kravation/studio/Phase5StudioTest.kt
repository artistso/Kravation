package com.artistso.kravation.studio

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class Phase5StudioTest {
    @Test
    fun fillThresholdStaysInThePerceptualRange() {
        assertEquals(0.01f, StudioMetrics.clampFill(0f), 0.0001f)
        assertEquals(0.95f, StudioMetrics.clampFill(2f), 0.0001f)
        assertEquals(0.4f, StudioMetrics.clampFill(0.4f), 0.0001f)
    }

    @Test
    fun horizontalDragAdjustsFillThreshold() {
        val raised = StudioMetrics.thresholdFromDrag(0.2f, 210f, 420f)
        assertEquals(0.7f, raised, 0.02f)
        val floored = StudioMetrics.thresholdFromDrag(0.05f, -400f, 420f)
        assertEquals(0.01f, floored, 0.0001f)
    }

    @Test
    fun toolOrdinalsMatchTheNativeContract() {
        assertEquals(0, StudioTool.Brush.ordinal)
        assertEquals(2, StudioTool.Lasso.ordinal)
        assertEquals(3, StudioTool.RectSelect.ordinal)
        assertEquals(4, StudioTool.Fill.ordinal)
        assertEquals(5, StudioTool.Liquify.ordinal)
        assertEquals(0, SelectionOp.Replace.ordinal)
        assertEquals(1, SelectionOp.Add.ordinal)
        assertEquals(2, SelectionOp.Subtract.ordinal)
        assertEquals(1, LiquifyMode.TwirlCW.ordinal)
        assertEquals(5, LiquifyMode.Reconstruct.ordinal)
        assertEquals(1, FilterKind.Blur.ordinal)
        assertEquals(4, GuideKind.Orthographic.ordinal)
    }

    @Test
    fun dwellAndAssistDistancesStayAtTheStudioDefaults() {
        assertEquals(400L, StudioMetrics.DWELL_MS)
        assertEquals(2.5f, StudioMetrics.DWELL_PX, 0.01f)
        assertEquals(18f, StudioMetrics.ASSIST_LOCK_PX, 0.01f)
        assertTrue(StudioMetrics.lockDistanceCanvasPx(2f) < StudioMetrics.ASSIST_LOCK_PX)
        assertEquals(9f, StudioMetrics.lockDistanceCanvasPx(2f), 0.01f)
    }

    @Test
    fun sizeSliderRemainsLogarithmic() {
        assertEquals(0.5f, CanvasUiState.sliderToSize(0f), 0.05f)
        assertEquals(256f, CanvasUiState.sliderToSize(1f), 1f)
        val mid = CanvasUiState.sliderToSize(0.5f)
        assertTrue(mid > 8f && mid < 24f)
    }
}
