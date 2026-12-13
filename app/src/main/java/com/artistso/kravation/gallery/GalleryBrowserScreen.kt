package com.artistso.kravation.gallery

import android.app.ActivityManager
import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.net.Uri
import android.os.Build
import android.util.DisplayMetrics
import android.view.WindowManager
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.safeDrawing
import androidx.compose.foundation.layout.safeGestures
import androidx.compose.foundation.layout.union
import androidx.compose.foundation.layout.windowInsetsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.grid.GridCells
import androidx.compose.foundation.lazy.grid.LazyVerticalGrid
import androidx.compose.foundation.lazy.grid.items
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.Text
import androidx.compose.material3.rememberModalBottomSheetState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import coil.compose.AsyncImage
import com.artistso.kravation.bridge.NativeRendererBridge
import com.artistso.kravation.ui.HiveCellShape
import com.artistso.kravation.ui.HivePanelShape
import com.artistso.kravation.ui.HiveGold
import com.artistso.kravation.ui.HiveLine
import com.artistso.kravation.ui.HiveMuted
import com.artistso.kravation.ui.HiveText
import com.artistso.kravation.ui.HiveGalleryBrush
import com.artistso.kravation.ui.HiveGoldBrush
import com.artistso.kravation.ui.HiveOnGold
import com.artistso.kravation.ui.HivePanelBrush
import com.artistso.kravation.ui.HiveRaised
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.File
import java.util.UUID

private val Glass = Color(0xFF1E201C)
private val Line = HiveLine
private val Accent = HiveGold
private val Muted = HiveMuted
private val PaperText = HiveText

@OptIn(ExperimentalMaterial3Api::class, ExperimentalLayoutApi::class)
@Composable
fun GalleryBrowserScreen(
    repository: GalleryRepository,
    nativeBridge: NativeRendererBridge,
    refreshKey: Int,
    onOpen: (GalleryProject) -> Unit,
) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    var projects by remember { mutableStateOf(emptyList<GalleryProject>()) }
    var wizardOpen by remember { mutableStateOf(false) }
    var notice by remember { mutableStateOf<String?>(null) }
    var pendingExport by remember { mutableStateOf<GalleryProject?>(null) }
    val screen = remember(context) { displaySize(context) }
    val totalMem = remember(context) { totalMemory(context) }

    LaunchedEffect(refreshKey) {
        projects = repository.list()
    }

    val exportLauncher = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/octet-stream")) { uri ->
        val project = pendingExport
        pendingExport = null
        if (uri == null || project == null) return@rememberLauncherForActivityResult
        scope.launch {
            val ok = exportProject(context, nativeBridge, project, uri)
            if (!ok) notice = "Export failed"
        }
    }
    val importLauncher = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri == null) return@rememberLauncherForActivityResult
        scope.launch {
            val imported = importAny(context, nativeBridge, repository.root, uri, totalMem)
            if (imported == null) {
                notice = "Import failed"
            } else {
                projects = repository.list()
                notice = null
            }
        }
    }

    BoxWithConstraints(modifier = Modifier.fillMaxSize().background(HiveGalleryBrush)
        .windowInsetsPadding(WindowInsets.safeDrawing.union(WindowInsets.safeGestures))) {
        val compact = maxWidth < 520.dp
        Column(modifier = Modifier.fillMaxSize().padding(horizontal = if (compact) 18.dp else 32.dp, vertical = 20.dp)) {
            if (compact) {
                GalleryBrand(compact = true)
                Row(modifier = Modifier.fillMaxWidth().padding(top = 14.dp),
                    horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    GalleryButton("Import") {
                        importLauncher.launch(arrayOf("application/zip", "application/octet-stream", "image/png", "image/jpeg"))
                    }
                    GalleryButton("+ New", filled = true) { wizardOpen = true }
                }
            } else {
                Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.fillMaxWidth()) {
                    GalleryBrand(compact = false)
                    Spacer(Modifier.weight(1f))
                    GalleryButton("Import") {
                        importLauncher.launch(arrayOf("application/zip", "application/octet-stream", "image/png", "image/jpeg"))
                    }
                    Spacer(Modifier.size(8.dp))
                    GalleryButton("+ New canvas", filled = true) { wizardOpen = true }
                }
            }
            Box(Modifier.padding(top = 20.dp).fillMaxWidth().height(1.dp).background(Line))
            Row(verticalAlignment = Alignment.Bottom, modifier = Modifier.fillMaxWidth().padding(top = 24.dp, bottom = 16.dp)) {
                Column {
                    Text("YOUR WORKSPACE", color = Accent, fontSize = 10.sp, fontWeight = FontWeight.Bold, letterSpacing = 1.5.sp)
                    Text("Gallery", color = PaperText, fontSize = 27.sp, fontWeight = FontWeight.SemiBold, lineHeight = 34.sp)
                }
                Spacer(Modifier.weight(1f))
                Text("${projects.size} ${if (projects.size == 1) "CANVAS" else "CANVASES"}", color = Muted,
                    fontSize = 10.sp, letterSpacing = 1.sp, modifier = Modifier.padding(bottom = 5.dp))
            }
            if (notice != null) {
                Text(notice ?: "", color = Accent, fontSize = 13.sp, modifier = Modifier.padding(bottom = 8.dp))
            }
            if (projects.isEmpty()) {
                Box(
                    modifier = Modifier.fillMaxWidth().weight(1f).padding(bottom = 24.dp)
                        .clip(HivePanelShape).background(HivePanelBrush)
                        .border(1.dp, Line, HivePanelShape),
                    contentAlignment = Alignment.Center,
                ) {
                    Column(horizontalAlignment = Alignment.CenterHorizontally) {
                        Canvas(Modifier.size(72.dp)) {
                            val line = Color(0xFF66717D)
                            drawRoundRect(line, topLeft = Offset(size.width * 0.18f, size.height * 0.13f),
                                size = androidx.compose.ui.geometry.Size(size.width * 0.62f, size.height * 0.69f),
                                cornerRadius = androidx.compose.ui.geometry.CornerRadius(8.dp.toPx()), style = Stroke(1.3.dp.toPx()))
                            drawLine(Accent, Offset(size.width * 0.34f, size.height * 0.66f),
                                Offset(size.width * 0.66f, size.height * 0.34f), 2.dp.toPx())
                        }
                        Text("No canvases yet", color = PaperText, fontSize = 16.sp, fontWeight = FontWeight.Medium)
                    }
                }
            } else {
                LazyVerticalGrid(
                    columns = GridCells.Adaptive(minSize = if (compact) 155.dp else 220.dp),
                    contentPadding = PaddingValues(bottom = 24.dp),
                    horizontalArrangement = Arrangement.spacedBy(16.dp),
                    verticalArrangement = Arrangement.spacedBy(16.dp),
                ) {
                    items(projects, key = { it.id }) { project ->
                        ProjectCard(
                            project = project,
                            onOpen = { onOpen(project) },
                            onRename = { title ->
                                scope.launch {
                                    repository.rename(project, title)
                                    projects = repository.list()
                                }
                            },
                            onDuplicate = {
                                scope.launch {
                                    repository.duplicate(project)
                                    projects = repository.list()
                                }
                            },
                            onExport = {
                                pendingExport = project
                                exportLauncher.launch("${sanitize(project.manifest.title)}.artdoc")
                            },
                            onDelete = {
                                scope.launch {
                                    repository.delete(project)
                                    projects = repository.list()
                                }
                            },
                        )
                    }
                }
            }
        }
    }

    if (wizardOpen) {
        val sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true)
        ModalBottomSheet(
            onDismissRequest = { wizardOpen = false },
            sheetState = sheetState,
            containerColor = Glass,
        ) {
            NewCanvasWizard(
                screen = screen,
                totalMemBytes = totalMem,
                onCreate = { spec ->
                    scope.launch {
                        val created = repository.create(
                            title = spec.title,
                            width = spec.width,
                            height = spec.height,
                            dpi = spec.dpi.toFloat(),
                            colorProfile = spec.profile,
                            backgroundColor = spec.background,
                            maxLayers = spec.maxLayers,
                        )
                        wizardOpen = false
                        if (created != null) {
                            projects = repository.list()
                            onOpen(created)
                        }
                    }
                },
            )
        }
    }
}

@Composable
private fun GalleryBrand(compact: Boolean) {
    Row(verticalAlignment = Alignment.CenterVertically) {
        Box(
            modifier = Modifier.size(42.dp).clip(HiveCellShape).background(HiveGoldBrush)
                .border(1.dp, HiveText.copy(alpha = 0.8f), HiveCellShape),
            contentAlignment = Alignment.Center,
        ) {
            Text("K", color = HiveOnGold, fontWeight = FontWeight.Black, fontSize = 23.sp)
        }
        Column(modifier = Modifier.padding(start = 10.dp)) {
            Text("KRAVATION", color = PaperText, fontSize = if (compact) 16.sp else 19.sp,
                fontWeight = FontWeight.Black, letterSpacing = 1.5.sp, lineHeight = 20.sp)
            Text("CREATIVE WORKSPACE", color = Muted, fontSize = 10.sp, letterSpacing = 1.sp, lineHeight = 13.sp)
        }
    }
}

@Composable
private fun ProjectCard(
    project: GalleryProject,
    onOpen: () -> Unit,
    onRename: (String) -> Unit,
    onDuplicate: () -> Unit,
    onExport: () -> Unit,
    onDelete: () -> Unit,
) {
    var menu by remember { mutableStateOf(false) }
    var renaming by remember { mutableStateOf(false) }
    var title by remember(project.manifest.title) { mutableStateOf(project.manifest.title) }
    val manifest = project.manifest
    Column(
        modifier = Modifier
            .clip(HivePanelShape)
            .background(HivePanelBrush)
            .border(1.dp, Line, HivePanelShape)
            .clickable(onClick = onOpen)
            .padding(10.dp),
    ) {
        Box(
            modifier = Modifier
                .fillMaxWidth()
                .height(168.dp)
                .clip(HivePanelShape)
                .background(parseHex(manifest.backgroundColor)),
        ) {
            if (project.thumbnail != null) {
                AsyncImage(
                    model = project.thumbnail,
                    contentDescription = manifest.title,
                    contentScale = ContentScale.Fit,
                    modifier = Modifier.fillMaxSize(),
                )
            }
        }
        Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.padding(top = 10.dp)) {
            if (renaming) {
                BasicTextField(
                    value = title,
                    onValueChange = { title = it.take(80) },
                    textStyle = TextStyle(color = Color.White, fontSize = 15.sp, fontWeight = FontWeight.Medium),
                    cursorBrush = SolidColor(Accent),
                    singleLine = true,
                    modifier = Modifier.weight(1f),
                )
            } else {
                Text(manifest.title, color = PaperText, fontSize = 15.sp, fontWeight = FontWeight.SemiBold,
                    maxLines = 1, overflow = TextOverflow.Ellipsis, modifier = Modifier.weight(1f))
            }
            Box {
                Text(
                    "•••",
                    color = Muted,
                    modifier = Modifier.clickable { menu = true }.padding(horizontal = 6.dp),
                )
                DropdownMenu(expanded = menu, onDismissRequest = { menu = false }) {
                    DropdownMenuItem(text = { Text(if (renaming) "Save name" else "Rename") }, onClick = {
                        menu = false
                        if (renaming) onRename(title)
                        renaming = !renaming
                    })
                    DropdownMenuItem(text = { Text("Duplicate") }, onClick = { menu = false; onDuplicate() })
                    DropdownMenuItem(text = { Text("Export .artdoc") }, onClick = { menu = false; onExport() })
                    DropdownMenuItem(text = { Text("Delete") }, onClick = { menu = false; onDelete() })
                }
            }
        }
        Text(
            "${manifest.width}×${manifest.height}  ${manifest.dpi.toInt()} dpi  ${manifest.layers.size} layers",
            color = Muted,
            fontSize = 12.sp,
            modifier = Modifier.padding(top = 2.dp),
        )
    }
}

private data class CanvasSpec(
    val title: String,
    val width: Int,
    val height: Int,
    val dpi: Int,
    val profile: ColorProfile,
    val background: String,
    val maxLayers: Int,
)

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun NewCanvasWizard(
    screen: CanvasPreset,
    totalMemBytes: Long,
    onCreate: (CanvasSpec) -> Unit,
) {
    var presetId by remember { mutableStateOf(screen.id) }
    var title by remember { mutableStateOf("Untitled") }
    var widthText by remember { mutableStateOf(screen.widthPx.toString()) }
    var heightText by remember { mutableStateOf(screen.heightPx.toString()) }
    var dpiText by remember { mutableStateOf(screen.dpi.toString()) }
    var unit by remember { mutableStateOf(DimensionUnit.PX) }
    var profile by remember { mutableStateOf(ColorProfile.DISPLAY_P3) }
    var background by remember { mutableStateOf(CanvasPresets.PAPER) }
    val presets = listOf(screen) + CanvasPresets.fixed()
    val dpi = dpiText.toDoubleOrNull() ?: screen.dpi.toDouble()
    val width = CanvasBudgetCalculator.toPixels(widthText.toDoubleOrNull() ?: 1.0, unit, dpi)
    val height = CanvasBudgetCalculator.toPixels(heightText.toDoubleOrNull() ?: 1.0, unit, dpi)
    val layers = CanvasBudgetCalculator.maxLayers(totalMemBytes, width, height).coerceAtMost(24)

    Column(modifier = Modifier.fillMaxWidth().verticalScroll(rememberScrollState()).padding(horizontal = 22.dp, vertical = 8.dp)) {
        Text("CREATE", color = Accent, fontSize = 10.sp, fontWeight = FontWeight.Bold, letterSpacing = 1.5.sp)
        Text("New canvas", color = PaperText, fontSize = 24.sp, fontWeight = FontWeight.SemiBold)
        FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp), modifier = Modifier.padding(top = 14.dp)) {
            presets.forEach { preset ->
                GalleryButton(preset.label, filled = preset.id == presetId) {
                    presetId = preset.id
                    widthText = preset.widthPx.toString()
                    heightText = preset.heightPx.toString()
                    dpiText = preset.dpi.toString()
                    unit = DimensionUnit.PX
                }
            }
        }
        Row(horizontalArrangement = Arrangement.spacedBy(12.dp), modifier = Modifier.padding(top = 16.dp)) {
            NumberField("Width", widthText, Modifier.weight(1f)) { widthText = it }
            NumberField("Height", heightText, Modifier.weight(1f)) { heightText = it }
            NumberField("DPI", dpiText, Modifier.weight(1f)) { dpiText = it }
        }
        FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp), modifier = Modifier.padding(top = 12.dp)) {
            DimensionUnit.entries.forEach { item ->
                GalleryButton(item.label, filled = unit == item) { unit = item }
            }
            ColorProfile.entries.forEach { item ->
                GalleryButton(item.label, filled = profile == item) { profile = item }
            }
            GalleryButton("Paper", filled = background == CanvasPresets.PAPER) { background = CanvasPresets.PAPER }
            GalleryButton("White", filled = background == CanvasPresets.WHITE) { background = CanvasPresets.WHITE }
        }
        Text(
            "$width × $height px   $layers layers",
            color = Accent,
            fontSize = 14.sp,
            fontWeight = FontWeight.Medium,
            modifier = Modifier.padding(top = 14.dp),
        )
        Row(modifier = Modifier.padding(top = 16.dp, bottom = 18.dp)) {
            BasicTextField(
                value = title,
                onValueChange = { title = it.take(80) },
                textStyle = TextStyle(color = Color.White, fontSize = 16.sp),
                cursorBrush = SolidColor(Accent),
                singleLine = true,
                modifier = Modifier.weight(1f).padding(end = 12.dp),
            )
            GalleryButton("Create", filled = true) {
                onCreate(CanvasSpec(title, width, height, dpi.toInt().coerceAtLeast(1), profile, background, layers))
            }
        }
    }
}

@Composable
private fun NumberField(label: String, value: String, modifier: Modifier, onChange: (String) -> Unit) {
    Column(modifier) {
        Text(label, color = Muted, fontSize = 11.sp)
        BasicTextField(
            value = value,
            onValueChange = { onChange(it.filter { ch -> ch.isDigit() || ch == '.' }.take(8)) },
            textStyle = TextStyle(color = Color.White, fontSize = 16.sp),
            cursorBrush = SolidColor(Accent),
            singleLine = true,
            modifier = Modifier
                .padding(top = 4.dp)
                .fillMaxWidth()
                .border(1.dp, Line, RoundedCornerShape(8.dp))
                .padding(horizontal = 8.dp, vertical = 8.dp),
        )
    }
}

@Composable
private fun GalleryButton(label: String, filled: Boolean = false, onClick: () -> Unit) {
    Text(
        text = label,
        color = if (filled) HiveOnGold else PaperText,
        fontSize = 13.sp,
        fontWeight = FontWeight.SemiBold,
        modifier = Modifier
            .clip(HiveCellShape)
            .background(if (filled) Accent else HiveRaised)
            .border(1.dp, if (filled) Accent else Line, HiveCellShape)
            .clickable(onClick = onClick)
            .padding(horizontal = 16.dp, vertical = 9.dp),
    )
}

private fun parseHex(hex: String): Color {
    val clean = hex.removePrefix("#")
    val value = clean.toLongOrNull(16) ?: return Color(0xFFF0EDEA)
    return Color(0xFF000000 or value)
}

private fun sanitize(title: String): String {
    val cleaned = title.trim().replace(Regex("[\\\\/:*?\"<>|]"), "").ifBlank { "Untitled" }
    return cleaned.take(60)
}

private fun displaySize(context: Context): CanvasPreset {
    val wm = context.getSystemService(WindowManager::class.java)
    val width: Int
    val height: Int
    if (Build.VERSION.SDK_INT >= 30) {
        val bounds = wm.currentWindowMetrics.bounds
        width = bounds.width()
        height = bounds.height()
    } else {
        val metrics = DisplayMetrics()
        @Suppress("DEPRECATION")
        wm.defaultDisplay.getRealMetrics(metrics)
        width = metrics.widthPixels
        height = metrics.heightPixels
    }
    val dpi = context.resources.displayMetrics.densityDpi.coerceAtLeast(72)
    return CanvasPresets.screen(width, height, dpi)
}

private fun totalMemory(context: Context): Long {
    val info = ActivityManager.MemoryInfo()
    context.getSystemService(ActivityManager::class.java).getMemoryInfo(info)
    return info.totalMem
}

private suspend fun exportProject(
    context: Context,
    bridge: NativeRendererBridge,
    project: GalleryProject,
    uri: Uri,
): Boolean = withContext(Dispatchers.IO) {
    val cache = File(context.cacheDir, "${project.id}.artdoc")
    val exported = bridge.exportDirectory(project.directory.absolutePath, cache.absolutePath)
    if (!exported) return@withContext false
    val copied = context.contentResolver.openOutputStream(uri)?.use { out ->
        cache.inputStream().use { it.copyTo(out) }
        true
    } ?: false
    cache.delete()
    copied
}

private suspend fun importAny(
    context: Context,
    bridge: NativeRendererBridge,
    root: File,
    uri: Uri,
    totalMem: Long,
): GalleryProject? = withContext(Dispatchers.IO) {
    root.mkdirs()
    val mime = context.contentResolver.getType(uri).orEmpty()
    val cache = File(context.cacheDir, "import-${UUID.randomUUID()}")
    context.contentResolver.openInputStream(uri)?.use { input ->
        cache.outputStream().use { input.copyTo(it) }
    } ?: return@withContext null
    val header = ByteArray(8)
    cache.inputStream().use { it.read(header) }
    val isZip = header[0] == 0x50.toByte() && header[1] == 0x4B.toByte()
    val isImage = mime.startsWith("image/") || header[0] == 0x89.toByte() || header[0] == 0xFF.toByte()
    val id = UUID.randomUUID().toString()
    val dest = File(root, id)
    val ok = if (isZip && !isImage) {
        bridge.importArtdoc(cache.absolutePath, dest.absolutePath)
    } else {
        importBitmap(context, bridge, dest, cache, totalMem)
    }
    cache.delete()
    if (!ok) {
        if (!isZip || isImage) dest.deleteRecursively()
        return@withContext null
    }
    val manifest = ManifestCodec.parse(File(dest, "manifest.json").readText()) ?: return@withContext null
    val thumb = File(dest, "thumbnail.webp").takeIf { it.isFile }
    GalleryProject(dest.name, dest, manifest, thumb)
}

private fun importBitmap(
    context: Context,
    bridge: NativeRendererBridge,
    dest: File,
    source: File,
    totalMem: Long,
): Boolean {
    val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
    BitmapFactory.decodeFile(source.absolutePath, bounds)
    if (bounds.outWidth <= 0 || bounds.outHeight <= 0) return false
    var sample = 1
    while (bounds.outWidth / sample > CanvasBudgetCalculator.MAX_CANVAS_PX ||
        bounds.outHeight / sample > CanvasBudgetCalculator.MAX_CANVAS_PX
    ) {
        sample *= 2
    }
    val bitmap = BitmapFactory.decodeFile(source.absolutePath, BitmapFactory.Options().apply {
        inSampleSize = sample
        inPreferredConfig = Bitmap.Config.ARGB_8888
    }) ?: return false
    val width = bitmap.width
    val height = bitmap.height
    val dpi = context.resources.displayMetrics.densityDpi.coerceAtLeast(72)
    val layers = CanvasBudgetCalculator.maxLayers(totalMem, width, height).coerceAtMost(24)
    val started = bridge.beginImageImport(
        directory = dest.absolutePath,
        width = width,
        height = height,
        dpi = dpi.toFloat(),
        colorProfile = ColorProfile.SRGB.wire,
        title = "Imported",
        backgroundColor = CanvasPresets.PAPER,
        maxLayers = layers,
    )
    if (!started) {
        bitmap.recycle()
        return false
    }
    val tile = 256
    val pixels = IntArray(tile * tile)
    val rgba = ByteArray(tile * tile * 4)
    var ok = true
    var ty = 0
    while (ok && ty * tile < height) {
        var tx = 0
        val tileH = minOf(tile, height - ty * tile)
        while (ok && tx * tile < width) {
            val tileW = minOf(tile, width - tx * tile)
            bitmap.getPixels(pixels, 0, tile, tx * tile, ty * tile, tileW, tileH)
            var paint = false
            var i = 0
            for (row in 0 until tileH) {
                val rowStart = row * tile
                for (col in 0 until tileW) {
                    val color = pixels[rowStart + col]
                    val alpha = (color ushr 24) and 0xFF
                    rgba[i] = ((color shr 16) and 0xFF).toByte()
                    rgba[i + 1] = ((color shr 8) and 0xFF).toByte()
                    rgba[i + 2] = (color and 0xFF).toByte()
                    rgba[i + 3] = alpha.toByte()
                    if (alpha != 0) paint = true
                    i += 4
                }
            }
            if (paint && !bridge.importImageTile(tx, ty, tileW, tileH, rgba)) {
                ok = false
            }
            tx += 1
        }
        ty += 1
    }
    bitmap.recycle()
    bridge.finishImageImport()
    return ok
}
