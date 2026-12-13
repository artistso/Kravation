package com.artistso.kravation.debug

import java.time.Instant
import java.time.ZoneOffset
import java.time.format.DateTimeFormatter

/**
 * Bounded, thread-safe diagnostic ring shared by the in-app debugger.
 * Native records merge by sequence so a repeated pull does not duplicate lines.
 * Evicted native sequences stay suppressed until the native ring drops them,
 * so a panel refresh cannot churn the oldest entries back in.
 */
class DiagnosticLogBuffer(
    private val capacity: Int = DEFAULT_CAPACITY,
) {
    init {
        require(capacity >= 1)
    }

    enum class Level { DEBUG, INFO, WARN, ERROR }

    enum class Source { APP, NATIVE }

    enum class Filter { ALL, NATIVE, WARN_AND_ERROR }

    data class Entry(
        val order: Long,
        val nativeSeq: Long?,
        val timestampMs: Long,
        val level: Level,
        val source: Source,
        val tag: String,
        val message: String,
    )

    private val lock = Any()
    private val entries = ArrayList<Entry>(capacity.coerceAtMost(DEFAULT_CAPACITY))
    private val suppressedNativeSeqs = HashSet<Long>()
    private var nextOrder = 1L

    fun append(level: Level, tag: String, message: String, timestampMs: Long) {
        val entry = Entry(
            order = 0L,
            nativeSeq = null,
            timestampMs = timestampMs,
            level = level,
            source = Source.APP,
            tag = sanitizeField(tag, MAX_TAG),
            message = sanitizeField(message, MAX_MESSAGE),
        )
        synchronized(lock) {
            entries.add(entry.copy(order = nextOrder++))
            evictOverflow()
        }
    }

    /**
     * Replaces the native window with [dump]. Lines use
     * `seq \t timestampMs \t level \t tag \t message`.
     * Returns how many new native rows were inserted.
     */
    fun mergeNativeDump(dump: String): Int {
        val parsed = parseNativeDump(dump)
        val incoming = parsed.mapNotNull { it.nativeSeq }.toSet()
        synchronized(lock) {
            suppressedNativeSeqs.retainAll(incoming)
            entries.removeAll { entry ->
                entry.source == Source.NATIVE && entry.nativeSeq !in incoming
            }
            val present = HashSet<Long>()
            for (entry in entries) {
                if (entry.source == Source.NATIVE) {
                    val seq = entry.nativeSeq
                    if (seq != null) {
                        present.add(seq)
                    }
                }
            }
            var added = 0
            for (line in parsed) {
                val seq = line.nativeSeq ?: continue
                if (seq in suppressedNativeSeqs || seq in present) {
                    continue
                }
                entries.add(line.copy(order = nextOrder++))
                present.add(seq)
                added++
            }
            evictOverflow()
            return added
        }
    }

    fun clear() {
        synchronized(lock) {
            entries.clear()
            suppressedNativeSeqs.clear()
        }
    }

    fun size(): Int = synchronized(lock) { entries.size }

    fun snapshot(filter: Filter = Filter.ALL): List<Entry> {
        synchronized(lock) {
            val copy = ArrayList<Entry>(entries.size)
            for (entry in entries) {
                if (matches(entry, filter)) {
                    copy.add(entry)
                }
            }
            copy.sortWith(compareBy({ it.timestampMs }, { it.order }))
            return copy
        }
    }

    fun formatReport(
        header: String,
        nativeSnapshot: String,
        crashTrace: String?,
        filter: Filter = Filter.ALL,
    ): String {
        val rows = snapshot(filter)
        return buildString(rows.size * 96 + header.length + nativeSnapshot.length + 256) {
            appendLine("=== Kravation Diagnostics ===")
            appendLine("timestamps=UTC")
            appendLine(header.trimEnd())
            appendLine()
            appendLine("=== Engine ===")
            if (nativeSnapshot.isBlank()) {
                appendLine("(none)")
            } else {
                appendLine(nativeSnapshot.trimEnd())
            }
            appendLine()
            appendLine("=== Last Crash ===")
            if (crashTrace.isNullOrBlank()) {
                appendLine("(none)")
            } else {
                appendLine(crashTrace.trimEnd())
            }
            appendLine()
            appendLine("=== Log ===")
            if (rows.isEmpty()) {
                appendLine("(empty)")
            } else {
                for (row in rows) {
                    appendLine(formatLine(row))
                }
            }
        }
    }

    private fun evictOverflow() {
        while (entries.size > capacity) {
            var oldest = 0
            for (index in 1 until entries.size) {
                val candidate = entries[index]
                val current = entries[oldest]
                val older = candidate.timestampMs < current.timestampMs ||
                    (candidate.timestampMs == current.timestampMs && candidate.order < current.order)
                if (older) {
                    oldest = index
                }
            }
            val removed = entries.removeAt(oldest)
            val seq = removed.nativeSeq
            if (removed.source == Source.NATIVE && seq != null) {
                suppressedNativeSeqs.add(seq)
            }
        }
    }

    companion object {
        const val DEFAULT_CAPACITY = 2000
        private const val MAX_TAG = 48
        private const val MAX_MESSAGE = 2000

        private val timestampFormatter: DateTimeFormatter =
            DateTimeFormatter.ofPattern("yyyy-MM-dd HH:mm:ss.SSS").withZone(ZoneOffset.UTC)

        private val fileStampFormatter: DateTimeFormatter =
            DateTimeFormatter.ofPattern("yyyyMMdd-HHmmss").withZone(ZoneOffset.UTC)

        fun formatTimestampUtc(epochMs: Long): String {
            return timestampFormatter.format(Instant.ofEpochMilli(epochMs))
        }

        fun debugReportFileName(epochMs: Long): String {
            return "kravation-debug-${fileStampFormatter.format(Instant.ofEpochMilli(epochMs))}.log"
        }

        fun formatLine(entry: Entry): String {
            val level = when (entry.level) {
                Level.DEBUG -> "D"
                Level.INFO -> "I"
                Level.WARN -> "W"
                Level.ERROR -> "E"
            }
            val source = when (entry.source) {
                Source.APP -> "APP"
                Source.NATIVE -> "NATIVE"
            }
            return "${formatTimestampUtc(entry.timestampMs)} $level $source ${entry.tag} ${entry.message}"
        }

        fun parseNativeDump(dump: String): List<Entry> {
            if (dump.isEmpty()) {
                return emptyList()
            }
            val parsed = ArrayList<Entry>()
            val seen = HashSet<Long>()
            for (raw in dump.split('\n')) {
                val line = raw.trimEnd('\r')
                if (line.isEmpty()) {
                    continue
                }
                val parts = line.split('\t', limit = 5)
                if (parts.size < 5) {
                    continue
                }
                val seq = parts[0].toLongOrNull() ?: continue
                val timestampMs = parts[1].toLongOrNull() ?: continue
                val level = levelFromChar(parts[2]) ?: continue
                if (!seen.add(seq)) {
                    continue
                }
                parsed.add(
                    Entry(
                        order = 0L,
                        nativeSeq = seq,
                        timestampMs = timestampMs,
                        level = level,
                        source = Source.NATIVE,
                        tag = sanitizeField(parts[3], MAX_TAG),
                        message = sanitizeField(parts[4], MAX_MESSAGE),
                    )
                )
            }
            return parsed
        }

        private fun matches(entry: Entry, filter: Filter): Boolean {
            return when (filter) {
                Filter.ALL -> true
                Filter.NATIVE -> entry.source == Source.NATIVE
                Filter.WARN_AND_ERROR -> entry.level == Level.WARN || entry.level == Level.ERROR
            }
        }

        private fun levelFromChar(token: String): Level? {
            return when (token) {
                "D" -> Level.DEBUG
                "I" -> Level.INFO
                "W" -> Level.WARN
                "E" -> Level.ERROR
                else -> null
            }
        }

        private fun sanitizeField(value: String, max: Int): String {
            val cleaned = value.replace('\n', ' ').replace('\r', ' ').replace('\t', ' ').trim()
            if (cleaned.isEmpty()) {
                return "-"
            }
            return if (cleaned.length <= max) cleaned else cleaned.substring(0, max)
        }
    }
}
