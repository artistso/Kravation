package com.artistso.kravation

import android.content.ComponentCallbacks2
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.darkColorScheme
import androidx.compose.ui.graphics.Color
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import com.artistso.kravation.bridge.NativeRendererBridge
import com.artistso.kravation.gallery.GalleryBrowserScreen
import com.artistso.kravation.gallery.GalleryProject
import com.artistso.kravation.gallery.GalleryRepository
import com.artistso.kravation.studio.ArtStudioScreen

class MainActivity : ComponentActivity() {
    private lateinit var nativeBridge: NativeRendererBridge

    override fun onCreate(savedInstanceState: Bundle?) {
        enableEdgeToEdge()
        super.onCreate(savedInstanceState)

        WindowCompat.getInsetsController(window, window.decorView).apply {
            hide(WindowInsetsCompat.Type.systemBars())
            systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        }

        nativeBridge = NativeRendererBridge(assets)
        nativeBridge.setAvailMem(NativeRendererBridge.availMemBytes(this))
        val repository = GalleryRepository(this)

        setContent {
            var openProject by remember { mutableStateOf<GalleryProject?>(null) }
            var refreshKey by remember { mutableIntStateOf(0) }
            MaterialTheme(colorScheme = darkColorScheme(
                primary = Color(0xFFFFC857),
                onPrimary = Color(0xFF241A0A),
                background = Color(0xFF111210),
                surface = Color(0xFF1E201C),
                onSurface = Color(0xFFFFF3D7),
            )) {
                val project = openProject
                if (project == null) {
                    GalleryBrowserScreen(
                        repository = repository,
                        nativeBridge = nativeBridge,
                        refreshKey = refreshKey,
                        onOpen = { next ->
                            if (nativeBridge.bindProject(next.directory.absolutePath)) {
                                openProject = next
                            }
                        },
                    )
                } else {
                    ArtStudioScreen(
                        project = project,
                        nativeBridge = nativeBridge,
                        onClose = {
                            openProject = null
                            refreshKey += 1
                        },
                    )
                }
            }
        }
    }

    override fun onTrimMemory(level: Int) {
        super.onTrimMemory(level)
        if (!::nativeBridge.isInitialized) return
        if (level >= ComponentCallbacks2.TRIM_MEMORY_RUNNING_LOW) {
            nativeBridge.setAvailMem(NativeRendererBridge.availMemBytes(this))
        }
    }

    override fun onDestroy() {
        if (::nativeBridge.isInitialized) {
            nativeBridge.releaseEngine()
        }
        super.onDestroy()
    }
}
