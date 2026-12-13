package com.artistso.kravation.gallery

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.util.Locale

class Phase4StorageTest {
    @Test
    fun manifestReplacementPreservesExistingOnFailure() {
        val root = kotlin.io.path.createTempDirectory("gallery-manifest").toFile()
        try {
            val dir = File(root, "project").apply { mkdirs() }
            val manifest = File(dir, "manifest.json")
            manifest.writeText("old")
            assertTrue(writeGalleryManifest(dir, "new"))
            assertEquals("new", manifest.readText())
            // A directory at the temporary path forces the write to fail.
            File(dir, "manifest.json.tmp").mkdir()
            assertFalse(writeGalleryManifest(dir, "lost"))
            assertEquals("new", manifest.readText())
        } finally {
            root.deleteRecursively()
        }
    }

    @Test
    fun cleanupKeepsAnimationRecoveryFiles() {
        val root = kotlin.io.path.createTempDirectory("gallery-recovery").toFile()
        try {
            val animation = File(root, "animation").apply { mkdirs() }
            val recovery = File(animation, "pending.tmp").apply { writeText("cel") }
            val paintingTemp = File(root, "manifest.json.tmp").apply { writeText("old") }
            cleanupPaintingTemps(root)
            assertTrue(recovery.exists())
            assertFalse(paintingTemp.exists())
        } finally {
            root.deleteRecursively()
        }
    }

    @Test
    fun ramBudgetFor4GiB() {
        val total = 4L shl 30
        assertEquals(1_503_238_553L, CanvasBudgetCalculator.tileBudgetBytes(total))
        assertEquals(66_355_200L, CanvasBudgetCalculator.layerBytes(3840, 2160))
        assertEquals(22, CanvasBudgetCalculator.rawMaxLayers(total, 3840, 2160))
        assertEquals(22, CanvasBudgetCalculator.maxLayers(total, 3840, 2160))
    }

    @Test
    fun ramBudgetFor8GiB() {
        val total = 8L shl 30
        assertEquals(3_006_477_107L, CanvasBudgetCalculator.tileBudgetBytes(total))
        assertEquals(45, CanvasBudgetCalculator.maxLayers(total, 3840, 2160))
    }

    @Test
    fun ramBudgetFor12GiB() {
        val total = 12L shl 30
        assertEquals(4_509_715_660L, CanvasBudgetCalculator.tileBudgetBytes(total))
        assertEquals(67, CanvasBudgetCalculator.maxLayers(total, 3840, 2160))
    }

    @Test
    fun ramBudgetFor16GiB() {
        val total = 16L shl 30
        assertEquals(6_012_954_214L, CanvasBudgetCalculator.tileBudgetBytes(total))
        assertEquals(90, CanvasBudgetCalculator.maxLayers(total, 3840, 2160))
    }

    @Test
    fun budgetClampsTinyAndHugeDevices() {
        assertEquals(CanvasBudgetCalculator.MIN_BUDGET_BYTES, CanvasBudgetCalculator.tileBudgetBytes(1L))
        assertEquals(CanvasBudgetCalculator.MAX_BUDGET_BYTES, CanvasBudgetCalculator.tileBudgetBytes(64L shl 30))
        assertEquals(1, CanvasBudgetCalculator.maxLayers(4L shl 30, 20000, 20000))
        assertEquals(CanvasBudgetCalculator.MAX_LAYERS, CanvasBudgetCalculator.maxLayers(16L shl 30, 64, 64))
    }

    @Test
    fun unitConversions() {
        assertEquals(256, CanvasBudgetCalculator.toPixels(256.0, DimensionUnit.PX, 300.0))
        assertEquals(2550, CanvasBudgetCalculator.toPixels(8.5, DimensionUnit.IN, 300.0))
        assertEquals(2480, CanvasBudgetCalculator.toPixels(21.0, DimensionUnit.CM, 300.0))
        assertEquals(28, CanvasBudgetCalculator.toPixels(10.0, DimensionUnit.MM, 72.0))
        assertEquals(1, CanvasBudgetCalculator.toPixels(0.0, DimensionUnit.IN, 300.0))
        assertEquals(CanvasBudgetCalculator.MAX_CANVAS_PX, CanvasBudgetCalculator.toPixels(1000.0, DimensionUnit.IN, 300.0))
    }

    @Test
    fun manifestRoundTripAndScannerSkipTiles() {
        val root = File(System.getProperty("java.io.tmpdir"), "kravation-gallery-test")
        root.deleteRecursively()
        val dir = File(root, "project-a")
        File(dir, "tiles").mkdirs()
        File(dir, "tiles/L1_0_0.lz4").writeBytes(byteArrayOf(1, 2, 3))
        val manifest = ArtManifest(
            title = "Night \"Study\"",
            lastModifiedMs = 1_700_000_000_000L,
            width = 2048,
            height = 1024,
            dpi = 300f,
            colorProfile = ColorProfile.DISPLAY_P3,
            backgroundColor = "#F0EDEA",
            maxLayers = 12,
            layers = listOf(
                LayerManifest(
                    id = 3,
                    name = "Ink",
                    opacity = 0.5f,
                    blendMode = "Multiply",
                    visible = false,
                    alphaLock = true,
                    clippingMask = true,
                    maskLayerId = 9,
                    activeTiles = listOf("1_2", "0_0"),
                ),
            ),
        )
        File(dir, "manifest.json").writeText(ManifestCodec.write(manifest))
        File(dir, "thumbnail.webp").writeBytes(byteArrayOf(0x52, 0x49, 0x46, 0x46))

        val parsed = ManifestCodec.parse(File(dir, "manifest.json").readText())
        assertNotNull(parsed)
        parsed!!
        assertEquals("Night \"Study\"", parsed.title)
        assertEquals(2048, parsed.width)
        assertEquals(1024, parsed.height)
        assertEquals(300f, parsed.dpi, 0.01f)
        assertEquals(ColorProfile.DISPLAY_P3, parsed.colorProfile)
        assertEquals("#F0EDEA", parsed.backgroundColor)
        assertEquals(256, parsed.tileSize)
        assertEquals(12, parsed.maxLayers)
        assertEquals(1, parsed.layers.size)
        assertEquals(3, parsed.layers[0].id)
        assertEquals("Ink", parsed.layers[0].name)
        assertEquals(0.5f, parsed.layers[0].opacity, 0.0001f)
        assertEquals("Multiply", parsed.layers[0].blendMode)
        assertFalse(parsed.layers[0].visible)
        assertTrue(parsed.layers[0].alphaLock)
        assertTrue(parsed.layers[0].clippingMask)
        assertEquals(9, parsed.layers[0].maskLayerId)
        assertEquals(listOf("1_2", "0_0"), parsed.layers[0].activeTiles)

        val nativeShaped = """
            {
              "formatVersion": 1,
              "title": "Field Notes",
              "lastModifiedMs": 42,
              "canvas": {
                "width": 256,
                "height": 256,
                "dpi": 144.0000,
                "colorProfile": "SRGB",
                "backgroundColor": "#F0EDEA",
                "tileSize": 256,
                "maxLayers": 24
              },
              "layers": [
                {
                  "id": 1,
                  "name": "Layer 1",
                  "opacity": 1.000000,
                  "blendMode": "Normal",
                  "visible": true,
                  "alphaLock": false,
                  "clippingMask": false,
                  "maskLayerId": null,
                  "activeTiles": ["0_0"]
                }
              ]
            }
        """.trimIndent()
        val native = ManifestCodec.parse(nativeShaped)
        assertNotNull(native)
        assertEquals("Field Notes", native!!.title)
        assertNull(native.layers[0].maskLayerId)
        assertEquals(listOf("0_0"), native.layers[0].activeTiles)
        assertNull(ManifestCodec.parse("{"))

        val scanned = ProjectScanner.scan(root)
        assertEquals(1, scanned.size)
        assertEquals("project-a", scanned[0].id)
        assertEquals(dir, scanned[0].directory)
        assertTrue(scanned[0].thumbnail?.name == "thumbnail.webp")
        assertTrue(File(dir, "tiles/L1_0_0.lz4").exists())
        root.deleteRecursively()
    }

    @Test
    fun manifestDecimalsStayDottedWhenTheLocaleUsesCommas() {
        val previous = Locale.getDefault()
        Locale.setDefault(Locale.GERMANY)
        try {
            val json = ManifestCodec.write(
                ArtManifest(
                    title = "Locale",
                    lastModifiedMs = 1L,
                    width = 64,
                    height = 64,
                    dpi = 300f,
                    colorProfile = ColorProfile.SRGB,
                    backgroundColor = "#F0EDEA",
                    maxLayers = 4,
                    layers = listOf(LayerManifest(id = 1, name = "Layer 1", opacity = 0.5f)),
                ),
            )
            assertTrue(json.contains("\"opacity\": 0.500000"))
            assertTrue(json.contains("\"dpi\": 300.0000"))
            assertFalse(json.contains("0,5"))
            assertNotNull(ManifestCodec.parse(json))
        } finally {
            Locale.setDefault(previous)
        }
    }
}
