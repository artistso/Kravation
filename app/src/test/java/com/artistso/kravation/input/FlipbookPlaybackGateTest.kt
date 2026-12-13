package com.artistso.kravation.input

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import kotlin.concurrent.thread

class FlipbookPlaybackGateTest {
    @Test fun pauseAndRestartInvalidateQueuedCommands() {
        val gate = FlipbookPlaybackGate()
        assertNull(gate.token())
        gate.setPlaying(true)
        val old = requireNotNull(gate.token())
        var switches = 0
        assertTrue(gate.runIfCurrent(old) { switches++; true })
        gate.setPlaying(false)
        assertFalse(gate.runIfCurrent(old) { switches++; true })
        gate.setPlaying(true)
        val fresh = requireNotNull(gate.token())
        assertFalse(gate.runIfCurrent(old) { switches++; true })
        assertTrue(gate.runIfCurrent(fresh) { switches++; true })
        assertEquals(2, switches)
    }

    @Test fun stopWaitsForExecutingCommand() {
        val gate = FlipbookPlaybackGate()
        gate.setPlaying(true)
        val token = requireNotNull(gate.token())
        val entered = CountDownLatch(1)
        val release = CountDownLatch(1)
        val stopped = CountDownLatch(1)
        val worker = thread {
            gate.runIfCurrent(token) {
                entered.countDown()
                release.await(5, TimeUnit.SECONDS)
                true
            }
        }
        assertTrue(entered.await(5, TimeUnit.SECONDS))
        val stopper = thread { gate.setPlaying(false); stopped.countDown() }
        try {
            assertFalse(stopped.await(100, TimeUnit.MILLISECONDS))
        } finally {
            release.countDown()
            worker.join(5000)
            stopper.join(5000)
        }
        assertTrue(stopped.await(5, TimeUnit.SECONDS))
        assertFalse(gate.runIfCurrent(token) { true })
    }
}
