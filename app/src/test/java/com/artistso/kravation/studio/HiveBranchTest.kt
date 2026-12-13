package com.artistso.kravation.studio

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class HiveBranchTest {
    @Test fun backNavigationReturnsToExpectedParent() {
        assertNull(HiveBranch.Root.parent())
        assertEquals(HiveBranch.Root, HiveBranch.More.parent())
        listOf(HiveBranch.Presets, HiveBranch.Tips, HiveBranch.Grain, HiveBranch.LayerFlags).forEach {
            assertEquals(HiveBranch.More, it.parent())
        }
    }

    @Test fun expandedCombsShareTheLatticeWithoutOverlappingCenters() {
        for (right in listOf(true, false)) {
            val cells = (0..9).map { expandedQuickCellCenter(it, right, 66f, 58f) }
            cells.forEachIndexed { index, p ->
                cells.forEachIndexed { other, q ->
                    if (index != other) assertFalse(inHiveCell(p.x - q.x, p.y - q.y, 66f, 58f))
                }
            }
            assertEquals(214.5f, cells.maxOf { it.x } + 33f, 0.001f)
        }
        assertFalse(canSpreadQuickComb(230f, 66f))
        assertTrue(canSpreadQuickComb(231f, 66f))
    }

    @Test fun latticeCentersAreInsideDistinctCellsInBothDirections() {
        for (right in listOf(true, false)) {
            val cells = (0..4).map { quickCellCenter(it, right, 66f, 58f) }
            cells.forEachIndexed { index, p ->
                assertTrue(inHiveCell(0f, 0f, 66f, 58f))
                cells.forEachIndexed { other, q ->
                    if (index != other) assertFalse(inHiveCell(p.x - q.x, p.y - q.y, 66f, 58f))
                }
            }
            assertEquals(115.5f, cells.maxOf { it.x } + 33f, 0.001f)
        }
    }
}
