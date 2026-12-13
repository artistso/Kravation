package com.artistso.kravation.studio

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class BrushSlotTest {
    @Test fun roundTrip() {
        val brush = BrushSlot(28.5f, 0.75f, 0.1f, 0.4f, 0.8f, 2, 1, 1.5f, 0.3f, true)
        assertEquals(brush, BrushSlot.decode(brush.encode()))
    }

    @Test fun rejectsBadValues() {
        assertNull(BrushSlot.decode(null))
        assertNull(BrushSlot.decode("1|NaN|1|0.1|0.5|0.5|0|0|1|0|1"))
        assertNull(BrushSlot.decode("1|18|1|0.1|0.5|0.5|3|0|1|0|1"))
        assertNull(BrushSlot.decode("2|18|1|0.1|0.5|0.5|0|0|1|0|1"))
        assertNull(BrushSlot.decode("1|18|1|0.1|0.5|0.5|0|0|1|0|true"))
    }
}
