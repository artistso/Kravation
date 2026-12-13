package com.artistso.kravation.debug

import android.app.ActivityManager
import android.content.ClipData
import android.content.ClipDescription
import android.content.ClipboardManager
import android.content.ContentValues
import android.content.Context
import android.os.Build
import android.os.Environment
import android.os.Handler
import android.os.Looper
import android.os.PersistableBundle
import android.os.Process
import android.provider.MediaStore
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import com.artistso.kravation.BuildConfig
import java.io.File
import java.io.PrintWriter
import java.io.StringWriter
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong

/**
 * Process-wide diagnostics: bounded log ring, last-crash file, clipboard copy,
 * and a MediaStore download. UI feedback stays in the debug panel.
 */
object KravationDebugger {
    private const val CRASH_FILE = "kravation-last-crash.txt"

    private val buffer = DiagnosticLogBuffer()
    private val generation = AtomicLong(0)
    private val installed = AtomicBoolean(false)
    private val mainHandler = Handler(Looper.getMainLooper())

    var revision by mutableIntStateOf(0)
        private set

    var crashTrace by mutableStateOf<String?>(null)
        private set

    fun generation(): Long = generation.get()

    fun install(context: Context) {
        if (!installed.compareAndSet(false, true)) {
            return
        }
        val app = context.applicationContext
        loadCrash(app)
        log(DiagnosticLogBuffer.Level.INFO, "Kravation", "debugger online")
        val previous = Thread.getDefaultUncaughtExceptionHandler()
        Thread.setDefaultUncaughtExceptionHandler { thread, error ->
            persistCrash(app, thread, error)
            if (previous != null) {
                previous.uncaughtException(thread, error)
            } else {
                Process.killProcess(Process.myPid())
            }
        }
    }

    fun log(level: DiagnosticLogBuffer.Level, tag: String, message: String) {
        buffer.append(level, tag, message, System.currentTimeMillis())
        bump()
    }

    fun mergeNative(dump: String, generationAtPull: Long): Boolean {
        if (generation.get() != generationAtPull) {
            return false
        }
        buffer.mergeNativeDump(dump)
        bump()
        return true
    }

    fun clearLogs() {
        generation.incrementAndGet()
        buffer.clear()
        bump()
    }

    fun snapshot(filter: DiagnosticLogBuffer.Filter): List<DiagnosticLogBuffer.Entry> {
        return buffer.snapshot(filter)
    }

    fun deviceHeader(context: Context): String {
        val memory = ActivityManager.MemoryInfo()
        val activityManager = context.getSystemService(ActivityManager::class.java)
        activityManager?.getMemoryInfo(memory)
        val abi = Build.SUPPORTED_ABIS.firstOrNull() ?: "unknown"
        val availMiB = memory.availMem / (1024L * 1024L)
        val totalMiB = memory.totalMem / (1024L * 1024L)
        return buildString {
            append("app=").append(BuildConfig.VERSION_NAME)
            append(" (").append(BuildConfig.VERSION_CODE).append(')')
            append('\n')
            append("build=").append(BuildConfig.BUILD_TYPE)
            append(" git=").append(BuildConfig.GIT_SHA)
            append('\n')
            append("api=").append(Build.VERSION.SDK_INT)
            append(" (").append(Build.VERSION.RELEASE).append(')')
            append('\n')
            append("device=").append(Build.MANUFACTURER).append(' ').append(Build.MODEL)
            append('\n')
            append("abi=").append(abi)
            append('\n')
            append("ramAvailMiB=").append(availMiB)
            append('\n')
            append("ramTotalMiB=").append(totalMiB)
            append('\n')
            append("lowMemory=").append(memory.lowMemory)
        }
    }

    fun buildReport(context: Context, engineSnapshot: String): String {
        return buffer.formatReport(
            header = deviceHeader(context),
            nativeSnapshot = engineSnapshot,
            crashTrace = crashTrace,
        )
    }

    fun copyToClipboard(context: Context, report: String): Boolean {
        val manager = context.getSystemService(ClipboardManager::class.java) ?: return false
        val clip = ClipData.newPlainText("Kravation diagnostics", report)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            val extras = PersistableBundle()
            extras.putBoolean(ClipDescription.EXTRA_IS_SENSITIVE, true)
            clip.description.extras = extras
        }
        manager.setPrimaryClip(clip)
        return true
    }

    /**
     * Writes [report] to the public Downloads collection. Returns the stored
     * display name, or null when MediaStore rejects the insert.
     */
    fun exportToDownloads(context: Context, report: String, epochMs: Long = System.currentTimeMillis()): String? {
        val fileName = DiagnosticLogBuffer.debugReportFileName(epochMs)
        val resolver = context.contentResolver
        val values = ContentValues()
        values.put(MediaStore.MediaColumns.DISPLAY_NAME, fileName)
        values.put(MediaStore.MediaColumns.MIME_TYPE, "text/plain")
        values.put(MediaStore.MediaColumns.RELATIVE_PATH, Environment.DIRECTORY_DOWNLOADS)
        values.put(MediaStore.MediaColumns.IS_PENDING, 1)
        val uri = resolver.insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, values) ?: return null
        try {
            val stream = resolver.openOutputStream(uri)
            if (stream == null) {
                resolver.delete(uri, null, null)
                return null
            }
            stream.use { output ->
                output.write(report.toByteArray(Charsets.UTF_8))
            }
            val published = ContentValues()
            published.put(MediaStore.MediaColumns.IS_PENDING, 0)
            resolver.update(uri, published, null, null)
            var saved = fileName
            resolver.query(
                uri,
                arrayOf(MediaStore.MediaColumns.DISPLAY_NAME),
                null,
                null,
                null,
            )?.use { cursor ->
                if (cursor.moveToFirst()) {
                    val stored = cursor.getString(0)
                    if (!stored.isNullOrBlank()) {
                        saved = stored
                    }
                }
            }
            return saved
        } catch (error: Throwable) {
            resolver.delete(uri, null, null)
            log(DiagnosticLogBuffer.Level.ERROR, "Debugger", "download failed")
            return null
        }
    }

    private fun loadCrash(context: Context) {
        val file = File(context.filesDir, CRASH_FILE)
        if (!file.isFile) {
            return
        }
        val text = try {
            file.readText(Charsets.UTF_8).trim()
        } catch (_: Throwable) {
            return
        }
        if (text.isEmpty()) {
            return
        }
        crashTrace = text
        buffer.append(
            DiagnosticLogBuffer.Level.ERROR,
            "Crash",
            "loaded previous crash trace",
            System.currentTimeMillis(),
        )
        bump()
    }

    private fun bump() {
        if (Looper.myLooper() == Looper.getMainLooper()) {
            revision++
        } else {
            mainHandler.post { revision++ }
        }
    }

    private fun persistCrash(context: Context, thread: Thread, error: Throwable) {
        val writer = StringWriter()
        error.printStackTrace(PrintWriter(writer))
        val text = buildString {
            append("thread=").append(thread.name).append('\n')
            append("exception=").append(error.javaClass.name).append('\n')
            append(writer.toString())
        }
        try {
            val dir = context.filesDir
            val tmp = File(dir, "$CRASH_FILE.tmp")
            tmp.writeText(text, Charsets.UTF_8)
            val dest = File(dir, CRASH_FILE)
            if (!tmp.renameTo(dest)) {
                dest.writeText(text, Charsets.UTF_8)
                tmp.delete()
            }
        } catch (_: Throwable) {
            // The process is already crashing. Keep the system handler alive.
        }
    }
}
