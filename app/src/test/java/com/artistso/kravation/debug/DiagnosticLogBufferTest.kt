package com.artistso.kravation.debug

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class DiagnosticLogBufferTest {
    @Test
    fun evictsOldestWhenOverCapacity() {
        val buffer = DiagnosticLogBuffer(3)
        buffer.append(DiagnosticLogBuffer.Level.INFO, "App", "m1", 1)
        buffer.append(DiagnosticLogBuffer.Level.INFO, "App", "m2", 2)
        buffer.append(DiagnosticLogBuffer.Level.INFO, "App", "m3", 3)
        buffer.append(DiagnosticLogBuffer.Level.WARN, "App", "m4", 4)
        buffer.append(DiagnosticLogBuffer.Level.ERROR, "App", "m5", 5)

        assertEquals(listOf("m3", "m4", "m5"), buffer.snapshot().map { it.message })
    }

    @Test
    fun formatsHeaderSnapshotCrashAndLogs() {
        val buffer = DiagnosticLogBuffer()
        buffer.append(DiagnosticLogBuffer.Level.INFO, "App", "studio ready", 100)
        buffer.mergeNativeDump("4\t50\tE\tVulkanContext\tdevice lost\n")

        val report = buffer.formatReport(
            header = "app=0.2.0-phase2 (2)\napi=35",
            nativeSnapshot = "renderer=Vulkan+GLES\ngpu=Adreno",
            crashTrace = "java.lang.IllegalStateException: boom",
        )

        assertTrue(report.contains("=== Kravation Diagnostics ==="))
        assertTrue(report.contains("timestamps=UTC"))
        assertTrue(report.contains("app=0.2.0-phase2 (2)"))
        assertTrue(report.contains("=== Engine ==="))
        assertTrue(report.contains("renderer=Vulkan+GLES"))
        assertTrue(report.contains("=== Last Crash ==="))
        assertTrue(report.contains("java.lang.IllegalStateException: boom"))
        assertTrue(report.contains("=== Log ==="))
        assertTrue(report.contains("1970-01-01 00:00:00.050 E NATIVE VulkanContext device lost"))
        assertTrue(report.contains("1970-01-01 00:00:00.100 I APP App studio ready"))
        assertTrue(report.indexOf("device lost") < report.indexOf("studio ready"))
    }

    @Test
    fun omitsCrashBodyWhenNoneWasRecorded() {
        val report = DiagnosticLogBuffer().formatReport("app=test", "renderer=idle", null)
        assertTrue(report.contains("=== Last Crash ===\n(none)"))
    }

    @Test
    fun filtersNativeAndWarnError() {
        val buffer = DiagnosticLogBuffer()
        buffer.append(DiagnosticLogBuffer.Level.INFO, "App", "info", 10)
        buffer.append(DiagnosticLogBuffer.Level.WARN, "App", "warn", 20)
        buffer.mergeNativeDump(
            "1\t30\tI\tGlesStrokeRenderer\tnative info\n" +
                "2\t40\tE\tVulkanContext\tnative error\n"
        )

        assertEquals(
            listOf("native info", "native error"),
            buffer.snapshot(DiagnosticLogBuffer.Filter.NATIVE).map { it.message },
        )
        assertEquals(
            listOf("warn", "native error"),
            buffer.snapshot(DiagnosticLogBuffer.Filter.WARN_AND_ERROR).map { it.message },
        )

        val warnReport = buffer.formatReport(
            header = "app=test",
            nativeSnapshot = "renderer=Vulkan+GLES",
            crashTrace = null,
            filter = DiagnosticLogBuffer.Filter.WARN_AND_ERROR,
        )
        assertTrue(warnReport.contains("warn"))
        assertTrue(warnReport.contains("native error"))
        assertFalse(warnReport.contains("native info"))
        assertFalse(warnReport.contains(" I APP "))
    }

    @Test
    fun mergesNativeDumpWithoutDuplicatingOrRevivingEvictedRows() {
        val buffer = DiagnosticLogBuffer(3)
        val dump = "1\t100\tI\tVulkan\tfirst\n" +
            "2\t200\tI\tVulkan\tsecond\n" +
            "3\t300\tW\tVulkan\tthird\n"
        assertEquals(3, buffer.mergeNativeDump(dump))
        assertEquals(0, buffer.mergeNativeDump(dump))
        assertEquals(3, buffer.size())

        buffer.append(DiagnosticLogBuffer.Level.ERROR, "App", "later", 400)
        buffer.append(DiagnosticLogBuffer.Level.INFO, "App", "latest", 500)
        assertEquals(listOf(300L, 400L, 500L), buffer.snapshot().map { it.timestampMs })

        assertEquals(0, buffer.mergeNativeDump(dump))
        assertEquals(3, buffer.size())
        assertTrue(buffer.snapshot().none { it.nativeSeq == 1L || it.nativeSeq == 2L })
        assertEquals(3L, buffer.snapshot().first { it.source == DiagnosticLogBuffer.Source.NATIVE }.nativeSeq)
    }

    @Test
    fun dropsNativeRowsMissingFromALaterDump() {
        val buffer = DiagnosticLogBuffer()
        buffer.mergeNativeDump("1\t10\tI\tT\ta\n2\t20\tE\tT\tb\n")
        buffer.append(DiagnosticLogBuffer.Level.INFO, "App", "keep", 15)
        assertEquals(0, buffer.mergeNativeDump("2\t20\tE\tT\tb\n"))
        assertEquals(listOf("keep", "b"), buffer.snapshot().map { it.message })
    }

    @Test
    fun ignoresMalformedNativeLinesAndDuplicateSequences() {
        val buffer = DiagnosticLogBuffer()
        val added = buffer.mergeNativeDump(
            "not a record\n" +
                "1\t10\tI\tTag\tfirst\n" +
                "1\t10\tI\tTag\tsecond\n" +
                "x\t10\tI\tTag\tbad seq\n"
        )
        assertEquals(1, added)
        assertEquals("first", buffer.snapshot().single().message)
    }

    @Test
    fun clearAllowsNativeSequencesToMergeAgain() {
        val buffer = DiagnosticLogBuffer(1)
        buffer.mergeNativeDump("1\t10\tI\tT\told\n8\t20\tE\tT\tnew\n")
        assertEquals("new", buffer.snapshot().single().message)
        buffer.clear()
        assertEquals(0, buffer.size())
        assertEquals(1, buffer.mergeNativeDump("1\t10\tI\tT\told\n"))
        assertEquals("old", buffer.snapshot().single().message)
    }

    @Test
    fun debugReportFileNameUsesUtcStamp() {
        assertEquals(
            "kravation-debug-19700101-000000.log",
            DiagnosticLogBuffer.debugReportFileName(0),
        )
    }
}
