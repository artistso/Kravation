package com.artistso.kravation.gallery

import java.io.File
import java.util.Locale

enum class ColorProfile(val wire: String, val label: String) {
    DISPLAY_P3("DISPLAY_P3", "Display P3"),
    SRGB("SRGB", "sRGB"),
    ;

    companion object {
        fun fromWire(value: String?): ColorProfile {
            return entries.firstOrNull { it.wire.equals(value, ignoreCase = true) } ?: SRGB
        }
    }
}

data class LayerManifest(
    val id: Int,
    val name: String,
    val opacity: Float = 1f,
    val blendMode: String = "Normal",
    val visible: Boolean = true,
    val alphaLock: Boolean = false,
    val clippingMask: Boolean = false,
    val maskLayerId: Int? = null,
    val activeTiles: List<String> = emptyList(),
)

data class ArtManifest(
    val formatVersion: Int = 1,
    val title: String,
    val lastModifiedMs: Long,
    val width: Int,
    val height: Int,
    val dpi: Float,
    val colorProfile: ColorProfile,
    val backgroundColor: String,
    val tileSize: Int = 256,
    val maxLayers: Int,
    val layers: List<LayerManifest>,
)

data class GalleryProject(
    val id: String,
    val directory: File,
    val manifest: ArtManifest,
    val thumbnail: File?,
)

data class CanvasPreset(
    val id: String,
    val label: String,
    val widthPx: Int,
    val heightPx: Int,
    val dpi: Int,
    val unit: DimensionUnit,
)

object CanvasPresets {
    const val PAPER = "#F0EDEA"
    const val WHITE = "#FFFFFF"

    fun screen(widthPx: Int, heightPx: Int, dpi: Int): CanvasPreset {
        return CanvasPreset(
            id = "screen",
            label = "Screen Size",
            widthPx = widthPx.coerceIn(1, CanvasBudgetCalculator.MAX_CANVAS_PX),
            heightPx = heightPx.coerceIn(1, CanvasBudgetCalculator.MAX_CANVAS_PX),
            dpi = dpi.coerceAtLeast(1),
            unit = DimensionUnit.PX,
        )
    }

    val square2k = CanvasPreset("square-2k", "Square 2K", 2048, 2048, 144, DimensionUnit.PX)
    val cinema4k = CanvasPreset("cinema-4k", "4K Cinema", 3840, 2160, 144, DimensionUnit.PX)
    val a4 = CanvasPreset("a4", "A4 Print", 2480, 3508, 300, DimensionUnit.MM)
    val comic = CanvasPreset("comic", "Comic Page", 1988, 3075, 300, DimensionUnit.IN)
    val pixel = CanvasPreset("pixel", "Pixel Art", 256, 256, 72, DimensionUnit.PX)

    fun fixed(): List<CanvasPreset> = listOf(square2k, cinema4k, a4, comic, pixel)
}

object ManifestCodec {
    fun write(manifest: ArtManifest): String {
        val layers = manifest.layers.joinToString(",\n") { layer ->
            val tiles = layer.activeTiles.joinToString(", ") { "\"${escape(it)}\"" }
            val mask = layer.maskLayerId?.toString() ?: "null"
            """    {
      "id": ${layer.id},
      "name": "${escape(layer.name)}",
      "opacity": ${String.format(Locale.US, "%.6f", layer.opacity)},
      "blendMode": "${escape(layer.blendMode)}",
      "visible": ${layer.visible},
      "alphaLock": ${layer.alphaLock},
      "clippingMask": ${layer.clippingMask},
      "maskLayerId": $mask,
      "activeTiles": [$tiles]
    }"""
        }
        return """{
  "formatVersion": ${manifest.formatVersion},
  "title": "${escape(manifest.title)}",
  "lastModifiedMs": ${manifest.lastModifiedMs},
  "canvas": {
    "width": ${manifest.width},
    "height": ${manifest.height},
    "dpi": ${String.format(Locale.US, "%.4f", manifest.dpi)},
    "colorProfile": "${escape(manifest.colorProfile.wire)}",
    "backgroundColor": "${escape(manifest.backgroundColor)}",
    "tileSize": ${manifest.tileSize},
    "maxLayers": ${manifest.maxLayers}
  },
  "layers": [
$layers
  ]
}
"""
    }

    fun parse(json: String): ArtManifest? {
        val root = Json.parse(json) as? Json.Obj ?: return null
        val version = root.number("formatVersion")?.toInt() ?: return null
        if (version != 1) return null
        val canvas = root.obj("canvas") ?: return null
        val width = canvas.number("width")?.toInt() ?: return null
        val height = canvas.number("height")?.toInt() ?: return null
        if (width !in 1..16384 || height !in 1..16384) return null
        val layersJson = root.array("layers") ?: return null
        val layers = layersJson.mapNotNull { item ->
            val obj = item as? Json.Obj ?: return@mapNotNull null
            val id = obj.number("id")?.toInt() ?: return@mapNotNull null
            val tiles = obj.array("activeTiles").orEmpty().mapNotNull { (it as? Json.Str)?.value }
            LayerManifest(
                id = id,
                name = obj.string("name") ?: "Layer $id",
                opacity = (obj.number("opacity") ?: 1.0).toFloat().coerceIn(0f, 1f),
                blendMode = obj.string("blendMode") ?: "Normal",
                visible = obj.bool("visible") ?: true,
                alphaLock = obj.bool("alphaLock") ?: false,
                clippingMask = obj.bool("clippingMask") ?: false,
                maskLayerId = obj.number("maskLayerId")?.toInt(),
                activeTiles = tiles,
            )
        }
        val resolved = if (layers.isEmpty()) listOf(LayerManifest(id = 1, name = "Layer 1")) else layers
        return ArtManifest(
            formatVersion = 1,
            title = root.string("title") ?: "Untitled",
            lastModifiedMs = root.number("lastModifiedMs")?.toLong() ?: 0L,
            width = width,
            height = height,
            dpi = (canvas.number("dpi") ?: 144.0).toFloat(),
            colorProfile = ColorProfile.fromWire(canvas.string("colorProfile")),
            backgroundColor = canvas.string("backgroundColor") ?: CanvasPresets.PAPER,
            tileSize = 256,
            maxLayers = (canvas.number("maxLayers") ?: 24.0).toInt().coerceAtLeast(1),
            layers = resolved,
        )
    }

    private fun escape(text: String): String {
        val out = StringBuilder(text.length + 4)
        for (ch in text) {
            when (ch) {
                '\\' -> out.append("\\\\")
                '"' -> out.append("\\\"")
                '\n' -> out.append("\\n")
                '\r' -> out.append("\\r")
                '\t' -> out.append("\\t")
                else -> if (ch.code < 0x20) out.append("\\u%04x".format(ch.code)) else out.append(ch)
            }
        }
        return out.toString()
    }
}

object ProjectScanner {
    fun scan(root: File): List<GalleryProject> {
        if (!root.isDirectory) return emptyList()
        val projects = root.listFiles()?.filter { it.isDirectory }.orEmpty()
        return projects.mapNotNull { dir ->
            val manifestFile = File(dir, "manifest.json")
            if (!manifestFile.isFile) return@mapNotNull null
            val manifest = runCatching { ManifestCodec.parse(manifestFile.readText()) }.getOrNull() ?: return@mapNotNull null
            val thumb = File(dir, "thumbnail.webp").takeIf { it.isFile }
            GalleryProject(dir.name, dir, manifest, thumb)
        }.sortedByDescending { it.manifest.lastModifiedMs }
    }
}

private sealed class Json {
    data class Obj(val fields: Map<String, Json>) : Json() {
        fun string(key: String): String? = (fields[key] as? Str)?.value
        fun number(key: String): Double? = (fields[key] as? Num)?.value
        fun bool(key: String): Boolean? = (fields[key] as? Bool)?.value
        fun obj(key: String): Obj? = fields[key] as? Obj
        fun array(key: String): List<Json>? = (fields[key] as? Arr)?.values
    }
    data class Arr(val values: List<Json>) : Json()
    data class Str(val value: String) : Json()
    data class Num(val value: Double) : Json()
    data class Bool(val value: Boolean) : Json()
    data object Null : Json()

    companion object {
        fun parse(text: String): Json? {
            val parser = Parser(text)
            val value = parser.parseValue() ?: return null
            parser.finish()
            return if (parser.index == text.length) value else null
        }

        private class Parser(val text: String) {
            var index = 0

            fun finish() {
                skip()
            }

            fun parseValue(): Json? {
                skip()
                if (index >= text.length) return null
                return when (text[index]) {
                    '{' -> parseObject()
                    '[' -> parseArray()
                    '"' -> parseString()?.let { Str(it) }
                    't', 'f' -> parseBool()
                    'n' -> parseNull()
                    else -> parseNumber()
                }
            }

            private fun parseObject(): Obj? {
                index++
                val fields = linkedMapOf<String, Json>()
                skip()
                if (peek('}')) {
                    index++
                    return Obj(fields)
                }
                while (index < text.length) {
                    skip()
                    val key = parseString() ?: return null
                    skip()
                    if (!peek(':')) return null
                    index++
                    val value = parseValue() ?: return null
                    fields[key] = value
                    skip()
                    if (peek(',')) {
                        index++
                        continue
                    }
                    if (peek('}')) {
                        index++
                        return Obj(fields)
                    }
                    return null
                }
                return null
            }

            private fun parseArray(): Arr? {
                index++
                val values = mutableListOf<Json>()
                skip()
                if (peek(']')) {
                    index++
                    return Arr(values)
                }
                while (index < text.length) {
                    val value = parseValue() ?: return null
                    values += value
                    skip()
                    if (peek(',')) {
                        index++
                        continue
                    }
                    if (peek(']')) {
                        index++
                        return Arr(values)
                    }
                    return null
                }
                return null
            }

            private fun parseString(): String? {
                if (!peek('"')) return null
                index++
                val out = StringBuilder()
                while (index < text.length) {
                    val ch = text[index++]
                    if (ch == '"') return out.toString()
                    if (ch != '\\') {
                        out.append(ch)
                        continue
                    }
                    if (index >= text.length) return null
                    when (val esc = text[index++]) {
                        '"', '\\', '/' -> out.append(esc)
                        'n' -> out.append('\n')
                        'r' -> out.append('\r')
                        't' -> out.append('\t')
                        'u' -> {
                            if (index + 4 > text.length) return null
                            val code = text.substring(index, index + 4).toIntOrNull(16) ?: return null
                            index += 4
                            out.append(code.toChar())
                        }
                        else -> return null
                    }
                }
                return null
            }

            private fun parseBool(): Bool? {
                if (text.startsWith("true", index)) {
                    index += 4
                    return Bool(true)
                }
                if (text.startsWith("false", index)) {
                    index += 5
                    return Bool(false)
                }
                return null
            }

            private fun parseNull(): Null? {
                if (!text.startsWith("null", index)) return null
                index += 4
                return Null
            }

            private fun parseNumber(): Num? {
                val start = index
                if (peek('-')) index++
                if (index >= text.length || !text[index].isDigit()) return null
                while (index < text.length && text[index].isDigit()) index++
                if (peek('.')) {
                    index++
                    while (index < text.length && text[index].isDigit()) index++
                }
                val token = text.substring(start, index)
                val value = token.toDoubleOrNull() ?: return null
                return Num(value)
            }

            private fun skip() {
                while (index < text.length && text[index].isWhitespace()) index++
            }

            private fun peek(ch: Char) = index < text.length && text[index] == ch
        }
    }
}
