package com.artistso.kravation.studio

import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.ensureActive
import java.io.File
import java.util.zip.Deflater
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream

internal const val FLIPBOOK_ZIP_LIMIT: Long = 512L * 1024 * 1024

// Both paths MUST be private scratch files owned by the caller. On any failure
// the incomplete ZIP is deleted. The renderer supplies one PNG at a time, so
// no full sequence of frames or pixel arrays crosses JNI or lives in memory.
internal suspend fun buildFlipbookSequenceZip(
    zipFile: File,
    frameFile: File,
    frameIds: IntArray,
    maxBytes: Long = FLIPBOOK_ZIP_LIMIT,
    renderFrame: (Int, File) -> Boolean,
    validateSnapshot: () -> Boolean,
    onProgress: suspend (Int) -> Unit = {},
): Boolean {
    var completed = false
    try {
        if (frameIds.isEmpty() || frameIds.size > 24 || frameIds.any { it <= 0 } ||
            frameIds.toSet().size != frameIds.size || maxBytes <= 0) return false
        var total = 0L
        zipFile.outputStream().buffered().use { output ->
            ZipOutputStream(output).use { zip ->
                zip.setLevel(Deflater.NO_COMPRESSION) // PNG data is already compressed.
                frameIds.forEachIndexed { index, id ->
                    currentCoroutineContext().ensureActive()
                    if (!renderFrame(id, frameFile)) return false
                    currentCoroutineContext().ensureActive()
                    val size = frameFile.length()
                    if (size <= 0 || size > maxBytes - total) return false
                    total += size
                    val name = "frame_${(index + 1).toString().padStart(4, '0')}.png"
                    zip.putNextEntry(ZipEntry(name))
                    frameFile.inputStream().buffered().use { input ->
                        val buffer = ByteArray(128 * 1024)
                        while (true) {
                            currentCoroutineContext().ensureActive()
                            val count = input.read(buffer)
                            if (count < 0) break
                            zip.write(buffer, 0, count)
                        }
                    }
                    zip.closeEntry()
                    onProgress(index + 1)
                }
            }
        }
        currentCoroutineContext().ensureActive()
        if (zipFile.length() <= 0 || zipFile.length() > maxBytes || !validateSnapshot()) return false
        completed = true
        return true
    } catch (cancelled: CancellationException) {
        throw cancelled
    } catch (_: Exception) {
        return false
    } finally {
        if (!completed) zipFile.delete()
    }
}
