package com.artistso.kravation.gallery

import android.content.Context
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import java.io.File
import java.util.UUID

class GalleryRepository(context: Context) {
    private val appContext = context.applicationContext
    val root: File = File(appContext.filesDir, "projects")

    suspend fun list(): List<GalleryProject> = withContext(Dispatchers.IO) {
        root.mkdirs()
        ProjectScanner.scan(root)
    }

    suspend fun create(
        title: String,
        width: Int,
        height: Int,
        dpi: Float,
        colorProfile: ColorProfile,
        backgroundColor: String,
        maxLayers: Int,
    ): GalleryProject? = withContext(Dispatchers.IO) {
        val safeWidth = width.coerceIn(1, CanvasBudgetCalculator.MAX_CANVAS_PX)
        val safeHeight = height.coerceIn(1, CanvasBudgetCalculator.MAX_CANVAS_PX)
        val id = UUID.randomUUID().toString()
        val dir = File(root, id)
        if (!File(dir, "tiles").mkdirs() && !File(dir, "tiles").isDirectory) return@withContext null
        val manifest = ArtManifest(
            title = title.ifBlank { "Untitled" },
            lastModifiedMs = System.currentTimeMillis(),
            width = safeWidth,
            height = safeHeight,
            dpi = dpi.coerceAtLeast(1f),
            colorProfile = colorProfile,
            backgroundColor = backgroundColor.ifBlank { CanvasPresets.PAPER },
            maxLayers = maxLayers.coerceIn(1, CanvasBudgetCalculator.MAX_LAYERS),
            layers = listOf(LayerManifest(id = 1, name = "Layer 1")),
        )
        val file = File(dir, "manifest.json")
        val tmp = File(dir, "manifest.json.tmp")
        tmp.writeText(ManifestCodec.write(manifest))
        if (!tmp.renameTo(file)) {
            tmp.delete()
            dir.deleteRecursively()
            return@withContext null
        }
        GalleryProject(id, dir, manifest, null)
    }

    suspend fun rename(project: GalleryProject, title: String): Boolean = withContext(Dispatchers.IO) {
        val updated = project.manifest.copy(
            title = title.ifBlank { project.manifest.title },
            lastModifiedMs = System.currentTimeMillis(),
        )
        writeManifest(project.directory, updated)
    }

    suspend fun delete(project: GalleryProject) = withContext(Dispatchers.IO) {
        project.directory.deleteRecursively()
    }

    suspend fun duplicate(project: GalleryProject): GalleryProject? = withContext(Dispatchers.IO) {
        val id = UUID.randomUUID().toString()
        val dest = File(root, id)
        if (!project.directory.copyRecursively(dest, overwrite = false)) {
            dest.deleteRecursively()
            return@withContext null
        }
        dest.walkBottomUp().forEach { file ->
            if (file.isFile && file.name.endsWith(".tmp")) file.delete()
        }
        val parsed = ManifestCodec.parse(File(dest, "manifest.json").readText()) ?: run {
            dest.deleteRecursively()
            return@withContext null
        }
        val updated = parsed.copy(
            title = "Copy of ${parsed.title}",
            lastModifiedMs = System.currentTimeMillis(),
        )
        if (!writeManifest(dest, updated)) {
            dest.deleteRecursively()
            return@withContext null
        }
        val thumb = File(dest, "thumbnail.webp").takeIf { it.isFile }
        GalleryProject(id, dest, updated, thumb)
    }

    private fun writeManifest(dir: File, manifest: ArtManifest): Boolean {
        val file = File(dir, "manifest.json")
        val tmp = File(dir, "manifest.json.tmp")
        tmp.writeText(ManifestCodec.write(manifest))
        if (!tmp.renameTo(file)) {
            if (file.exists()) file.delete()
            if (!tmp.renameTo(file)) {
                tmp.delete()
                return false
            }
        }
        return true
    }
}
