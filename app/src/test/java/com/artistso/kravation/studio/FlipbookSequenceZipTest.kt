package com.artistso.kravation.studio

import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.nio.file.Files
import java.util.zip.ZipFile

class FlipbookSequenceZipTest {
    @Test fun orderedEntriesAndBlankFramesRoundTrip() = runBlocking {
        val dir = Files.createTempDirectory("flipbook-zip").toFile()
        try {
            val zip = dir.resolve("out.zip")
            val frame = dir.resolve("temp.png")
            val progress = mutableListOf<Int>()
            assertTrue(buildFlipbookSequenceZip(zip, frame, intArrayOf(30, 10, 20),
                renderFrame = { id, file -> file.writeBytes(byteArrayOf(id.toByte())); true },
                validateSnapshot = { true }, onProgress = { progress += it }))
            ZipFile(zip).use { archive ->
                val entries = archive.entries().asSequence().toList()
                assertEquals(listOf("frame_0001.png", "frame_0002.png", "frame_0003.png"), entries.map { it.name })
                assertArrayEquals(byteArrayOf(30), archive.getInputStream(entries[0]).readBytes())
                assertArrayEquals(byteArrayOf(10), archive.getInputStream(entries[1]).readBytes())
                assertArrayEquals(byteArrayOf(20), archive.getInputStream(entries[2]).readBytes())
            }
            assertEquals(listOf(1, 2, 3), progress)
        } finally { dir.deleteRecursively() }
    }

    @Test fun failureAndChangesDoNotLeavePartialZip() = runBlocking {
        val dir = Files.createTempDirectory("flipbook-zip-fail").toFile()
        try {
            val zip = dir.resolve("out.zip")
            val frame = dir.resolve("temp.png")
            val ids = intArrayOf(1, 2)
            assertFalse(buildFlipbookSequenceZip(zip, frame, ids,
                renderFrame = { id, file -> file.writeBytes(byteArrayOf(7)); id != 2 }, validateSnapshot = { true }))
            assertFalse(zip.exists())
            assertFalse(buildFlipbookSequenceZip(zip, frame, ids,
                renderFrame = { _, file -> file.writeBytes(byteArrayOf(7)); true }, validateSnapshot = { false }))
            assertFalse(zip.exists())
            assertFalse(buildFlipbookSequenceZip(zip, frame, ids, maxBytes = 1,
                renderFrame = { _, file -> file.writeBytes(byteArrayOf(7)); true }, validateSnapshot = { true }))
            assertFalse(zip.exists())
            assertFalse(buildFlipbookSequenceZip(zip, frame, intArrayOf(1, 1),
                renderFrame = { _, _ -> error("must not render") }, validateSnapshot = { true }))
            assertFalse(zip.exists())
        } finally { dir.deleteRecursively() }
    }

    @Test fun cancellationRemovesPartialZip() = runBlocking {
        val dir = Files.createTempDirectory("flipbook-zip-cancel").toFile()
        try {
            val zip = dir.resolve("out.zip")
            val frame = dir.resolve("temp.png")
            try {
                buildFlipbookSequenceZip(zip, frame, intArrayOf(1, 2),
                    renderFrame = { _, file -> file.writeBytes(byteArrayOf(1)); true },
                    validateSnapshot = { true }, onProgress = { throw CancellationException("stop") })
                error("cancellation must propagate")
            } catch (_: CancellationException) { }
            assertFalse(zip.exists())
        } finally { dir.deleteRecursively() }
    }
}
