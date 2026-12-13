package com.artistso.kravation.debug

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.ExperimentalComposeUiApi
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.input.pointer.pointerInteropFilter
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.artistso.kravation.bridge.NativeRendererBridge
import com.artistso.kravation.ui.HiveGold
import com.artistso.kravation.ui.HiveLine
import com.artistso.kravation.ui.HiveMuted
import com.artistso.kravation.ui.HiveOnGold
import com.artistso.kravation.ui.HivePanelBrush
import com.artistso.kravation.ui.HivePanelShape
import com.artistso.kravation.ui.HiveRaised
import com.artistso.kravation.ui.HiveText
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

@OptIn(ExperimentalComposeUiApi::class)
@Composable
fun DebugOverlay(
    nativeBridge: NativeRendererBridge,
    onClose: () -> Unit,
    modifier: Modifier = Modifier,
) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    var filter by remember { mutableStateOf(DiagnosticLogBuffer.Filter.ALL) }
    var header by remember { mutableStateOf(KravationDebugger.deviceHeader(context)) }
    var engineSnapshot by remember { mutableStateOf("") }
    var copyLabel by remember { mutableStateOf("Copy") }
    var copyPulse by remember { mutableIntStateOf(0) }
    var statusLine by remember { mutableStateOf("") }
    val revision = KravationDebugger.revision
    val crashTrace = KravationDebugger.crashTrace
    val rows = remember(revision, filter) { KravationDebugger.snapshot(filter) }

    LaunchedEffect(copyPulse) {
        if (copyPulse == 0) {
            return@LaunchedEffect
        }
        copyLabel = "Copied"
        delay(1400)
        copyLabel = "Copy"
    }

    LaunchedEffect(nativeBridge) {
        while (isActive) {
            header = KravationDebugger.deviceHeader(context)
            val pulled = pullNative(nativeBridge)
            engineSnapshot = pulled.snapshot
            KravationDebugger.mergeNative(pulled.dump, pulled.generation)
            delay(700)
        }
    }

    Box(
        modifier = modifier
            .padding(10.dp)
            .width(420.dp)
            .fillMaxHeight(0.84f)
            .clip(HivePanelShape)
            .background(HivePanelBrush)
            .border(1.dp, HiveLine, HivePanelShape),
    ) {
        Box(
            modifier = Modifier
                .matchParentSize()
                .pointerInteropFilter { true },
        )
        Column(
            modifier = Modifier
                .fillMaxSize()
                .padding(horizontal = 12.dp, vertical = 10.dp),
            verticalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                Text(
                    text = "Diagnostics",
                    color = HiveText,
                    fontSize = 13.sp,
                    fontWeight = FontWeight.SemiBold,
                )
                FilterChip(label = "Close", selected = false, onClick = onClose)
            }
            Text(
                text = summaryText(header, engineSnapshot),
                color = HiveMuted,
                fontSize = 10.sp,
                lineHeight = 13.sp,
                fontFamily = FontFamily.Monospace,
            )
            if (!crashTrace.isNullOrBlank()) {
                Text(
                    text = crashTrace.lineSequence().take(2).joinToString("\n"),
                    color = Color(0xFFFB7185),
                    fontSize = 10.sp,
                    lineHeight = 13.sp,
                    fontFamily = FontFamily.Monospace,
                    maxLines = 2,
                )
            }
            Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                FilterChip(
                    label = "All",
                    selected = filter == DiagnosticLogBuffer.Filter.ALL,
                    onClick = { filter = DiagnosticLogBuffer.Filter.ALL },
                )
                FilterChip(
                    label = "Native",
                    selected = filter == DiagnosticLogBuffer.Filter.NATIVE,
                    onClick = { filter = DiagnosticLogBuffer.Filter.NATIVE },
                )
                FilterChip(
                    label = "Warn & Error",
                    selected = filter == DiagnosticLogBuffer.Filter.WARN_AND_ERROR,
                    onClick = { filter = DiagnosticLogBuffer.Filter.WARN_AND_ERROR },
                )
                FilterChip(
                    label = "Clear",
                    selected = false,
                    tint = Color(0x33F43F5E),
                    textColor = Color(0xFFFDA4AF),
                    onClick = {
                        KravationDebugger.clearLogs()
                        scope.launch(Dispatchers.Default) {
                            nativeBridge.clearNativeDiagnostics()
                        }
                    },
                )
            }
            LazyColumn(
                modifier = Modifier
                    .fillMaxWidth()
                    .weight(1f),
                verticalArrangement = Arrangement.spacedBy(2.dp),
            ) {
                items(rows, key = { it.order }) { entry ->
                    Text(
                        text = DiagnosticLogBuffer.formatLine(entry),
                        color = logColor(entry.level),
                        fontSize = 10.sp,
                        lineHeight = 13.sp,
                        fontFamily = FontFamily.Monospace,
                    )
                }
            }
            Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                FilterChip(
                    label = copyLabel,
                    selected = copyLabel == "Copied",
                    onClick = {
                        scope.launch {
                            val pulled = pullNative(nativeBridge)
                            engineSnapshot = pulled.snapshot
                            KravationDebugger.mergeNative(pulled.dump, pulled.generation)
                            val report = KravationDebugger.buildReport(context, pulled.snapshot)
                            val copied = withContext(Dispatchers.Default) {
                                KravationDebugger.copyToClipboard(context, report)
                            }
                            if (copied) {
                                copyPulse++
                            } else {
                                statusLine = "Copy failed"
                            }
                        }
                    },
                )
                FilterChip(
                    label = "Download",
                    selected = false,
                    onClick = {
                        scope.launch {
                            val pulled = pullNative(nativeBridge)
                            engineSnapshot = pulled.snapshot
                            KravationDebugger.mergeNative(pulled.dump, pulled.generation)
                            val report = KravationDebugger.buildReport(context, pulled.snapshot)
                            val saved = withContext(Dispatchers.IO) {
                                KravationDebugger.exportToDownloads(context, report)
                            }
                            statusLine = saved ?: "Export failed"
                        }
                    },
                )
            }
            Text(
                text = statusLine.ifEmpty { " " },
                color = HiveMuted,
                fontSize = 10.sp,
                fontFamily = FontFamily.Monospace,
                maxLines = 1,
            )
        }
    }
}

private data class NativePull(
    val dump: String,
    val snapshot: String,
    val generation: Long,
)

private fun summaryText(header: String, engineSnapshot: String): String {
    val engine = engineSnapshot.trimEnd()
    return if (engine.isEmpty()) header else header + "\n" + engine
}

private suspend fun pullNative(nativeBridge: NativeRendererBridge): NativePull {
    val generation = KravationDebugger.generation()
    val dump = withContext(Dispatchers.Default) { nativeBridge.pullNativeDiagnostics() }
    val snapshot = withContext(Dispatchers.Default) { nativeBridge.pullEngineSnapshot() }
    return NativePull(dump, snapshot, generation)
}

@Composable
private fun FilterChip(
    label: String,
    selected: Boolean,
    onClick: () -> Unit,
    tint: Color = if (selected) HiveGold else HiveRaised,
    textColor: Color = if (selected) HiveOnGold else HiveText,
) {
    Text(
        text = label,
        color = textColor,
        fontSize = 11.sp,
        fontWeight = FontWeight.SemiBold,
        modifier = Modifier
            .clip(RoundedCornerShape(8.dp))
            .background(tint)
            .clickable(onClick = onClick)
            .padding(horizontal = 8.dp, vertical = 4.dp),
    )
}

private fun logColor(level: DiagnosticLogBuffer.Level): Color {
    return when (level) {
        DiagnosticLogBuffer.Level.DEBUG -> Color(0xFF8B97AB)
        DiagnosticLogBuffer.Level.INFO -> Color(0xFFD5DEEC)
        DiagnosticLogBuffer.Level.WARN -> Color(0xFFFBBF24)
        DiagnosticLogBuffer.Level.ERROR -> Color(0xFFFB7185)
    }
}
