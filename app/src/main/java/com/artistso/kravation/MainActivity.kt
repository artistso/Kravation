package com.artistso.kravation

import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import com.artistso.kravation.bridge.NativeRendererBridge
import com.artistso.kravation.input.LowLatencyCanvasView

private data class SwatchPreset(
    val name: String,
    val color: Color,
    val r: Float,
    val g: Float,
    val b: Float
)

private val Phase1Swatches = listOf(
    SwatchPreset("Chalk", Color(0xFFF6F8FC), 0.965f, 0.973f, 0.988f),
    SwatchPreset("Cyan", Color(0xFF38BDF8), 0.220f, 0.741f, 0.973f),
    SwatchPreset("Coral", Color(0xFFFB7185), 0.984f, 0.443f, 0.522f),
    SwatchPreset("Amber", Color(0xFFFBBF24), 0.984f, 0.749f, 0.141f),
    SwatchPreset("Mint", Color(0xFF34D399), 0.204f, 0.827f, 0.600f)
)

private data class SizePreset(val label: String, val radiusPx: Float)

private val Phase1Sizes = listOf(
    SizePreset("S", 8f),
    SizePreset("M", 18f),
    SizePreset("L", 38f)
)

class MainActivity : ComponentActivity() {
    private lateinit var nativeBridge: NativeRendererBridge

    override fun onCreate(savedInstanceState: Bundle?) {
        enableEdgeToEdge()
        super.onCreate(savedInstanceState)

        // Immersive distraction-free tablet workspace
        WindowCompat.getInsetsController(window, window.decorView).apply {
            hide(WindowInsetsCompat.Type.systemBars())
            systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        }

        nativeBridge = NativeRendererBridge(assets)

        setContent {
            MaterialTheme(colorScheme = darkColorScheme()) {
                KravationPhase1Workspace(nativeBridge = nativeBridge)
            }
        }
    }

    override fun onDestroy() {
        if (::nativeBridge.isInitialized) {
            nativeBridge.releaseEngine()
        }
        super.onDestroy()
    }
}

@Composable
private fun KravationPhase1Workspace(nativeBridge: NativeRendererBridge) {
    var canvasViewRef by remember { mutableStateOf<LowLatencyCanvasView?>(null) }
    var selectedSwatchIndex by remember { mutableIntStateOf(0) }
    var selectedSizeIndex by remember { mutableIntStateOf(1) }
    var stylusOnly by remember { mutableStateOf(false) }
    val gpuBadgeText = remember(nativeBridge) { nativeBridge.getGpuStatus() }

    LaunchedEffect(selectedSwatchIndex, selectedSizeIndex) {
        val swatch = Phase1Swatches[selectedSwatchIndex]
        val size = Phase1Sizes[selectedSizeIndex]
        nativeBridge.setBrushSrgbColorAndRadius(
            baseRadiusPx = size.radiusPx,
            srgbR = swatch.r,
            srgbG = swatch.g,
            srgbB = swatch.b,
            opacity = 1.0f
        )
    }

    LaunchedEffect(stylusOnly, canvasViewRef) {
        canvasViewRef?.stylusOnlyMode = stylusOnly
    }

    Box(
        modifier = Modifier
            .fillMaxSize()
            .background(Color(0xFF14161B))
    ) {
        AndroidView(
            factory = { ctx ->
                LowLatencyCanvasView(ctx, nativeBridge).also { view ->
                    view.stylusOnlyMode = stylusOnly
                    canvasViewRef = view
                }
            },
            modifier = Modifier.fillMaxSize(),
            onRelease = { view ->
                if (canvasViewRef === view) {
                    canvasViewRef = null
                }
                view.release()
            }
        )

        // Compact floating Phase 1 studio pill (GPU verification, swatches, brush size, palm mode, clear)
        Surface(
            modifier = Modifier
                .align(Alignment.TopEnd)
                .padding(top = 14.dp, end = 16.dp),
            shape = RoundedCornerShape(24.dp),
            color = Color(0xCC1E222B),
            tonalElevation = 6.dp
        ) {
            Row(
                modifier = Modifier.padding(horizontal = 14.dp, vertical = 8.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(10.dp)
            ) {
                Text(
                    text = "Kravation · $gpuBadgeText",
                    color = Color(0xFFB8C2D6),
                    fontSize = 11.sp,
                    fontWeight = FontWeight.Medium
                )

                // Color swatches
                Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    Phase1Swatches.forEachIndexed { idx, swatch ->
                        val isSelected = idx == selectedSwatchIndex
                        Box(
                            modifier = Modifier
                                .size(22.dp)
                                .clip(CircleShape)
                                .background(swatch.color)
                                .border(
                                    width = if (isSelected) 2.dp else 1.dp,
                                    color = if (isSelected) Color.White else Color(0x55000000),
                                    shape = CircleShape
                                )
                                .clickable { selectedSwatchIndex = idx }
                        )
                    }
                }

                // Size pills
                Row(horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                    Phase1Sizes.forEachIndexed { idx, sizePreset ->
                        val isSelected = idx == selectedSizeIndex
                        Box(
                            modifier = Modifier
                                .clip(RoundedCornerShape(10.dp))
                                .background(
                                    if (isSelected) Color(0xFF3B82F6) else Color(0x33FFFFFF)
                                )
                                .clickable { selectedSizeIndex = idx }
                                .padding(horizontal = 8.dp, vertical = 4.dp),
                            contentAlignment = Alignment.Center
                        ) {
                            Text(
                                text = sizePreset.label,
                                color = Color.White,
                                fontSize = 11.sp,
                                fontWeight = FontWeight.SemiBold
                            )
                        }
                    }
                }

                // Input mode toggle (Stylus+Touch vs strict Stylus Only)
                Box(
                    modifier = Modifier
                        .clip(RoundedCornerShape(10.dp))
                        .background(
                            if (stylusOnly) Color(0xFF10B981) else Color(0x33FFFFFF)
                        )
                        .clickable { stylusOnly = !stylusOnly }
                        .padding(horizontal = 9.dp, vertical = 4.dp),
                    contentAlignment = Alignment.Center
                ) {
                    Text(
                        text = if (stylusOnly) "Stylus Only" else "Stylus + Touch",
                        color = Color.White,
                        fontSize = 11.sp,
                        fontWeight = FontWeight.Medium
                    )
                }

                // Clear canvas button
                Box(
                    modifier = Modifier
                        .clip(RoundedCornerShape(10.dp))
                        .background(Color(0x33F43F5E))
                        .clickable { canvasViewRef?.clearCanvas() }
                        .padding(horizontal = 9.dp, vertical = 4.dp),
                    contentAlignment = Alignment.Center
                ) {
                    Text(
                        text = "Clear",
                        color = Color(0xFFFDA4AF),
                        fontSize = 11.sp,
                        fontWeight = FontWeight.SemiBold
                    )
                }
            }
        }
    }
}
