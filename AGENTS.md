# Kravation — Agent Guidelines

## Environment & Toolchain

- **Cloud Build Environment**: Google-managed `linux-x86_64` container cross-compiling `arm64-v8a` for an Android tablet.
- **Automated Setup**: `.agents/environment.json` runs `bash scripts/cloud-android-setup.sh`, which ensures `ANDROID_HOME` (`/opt/android-sdk`), Android SDK 35 (`platforms;android-35`, `build-tools;35.0.0`), NDK `27.2.12479018`, CMake `3.22.1`, `ninja`, and `glslangValidator` (`glslang-tools`) are installed and writes `local.properties`.
- **No Host-Architecture Overrides**: Because builds run on standard `x86_64` Linux while cross-compiling `abiFilters += listOf("arm64-v8a")`, do **not** add `android.aapt2FromMavenOverride` or ARM64-host NDK workarounds. Keep standard `ndkVersion = "27.2.12479018"` in `app/build.gradle.kts`.

## Architectural Contracts

- **Target Platform**: Android API 29+ (`minSdk = 29`, `compileSdk = 35`, `namespace = "com.artistso.kravation"`), Kotlin 2.0 + Jetpack Compose UI, C++20 NDK core engine (`artengine_native`, `abiFilters = ["arm64-v8a"]`).
- **Graphics & Latency**: Active stroke rendering uses `androidx.graphics.lowlatency.GLFrontBufferedRenderer` + `MotionEventPredictor` (`requestUnbufferedDispatch`). Persistent layer storage and compositing run in Vulkan 1.1+ (`VK_EXT_descriptor_indexing` enabled when supported).
- **Zero-Copy GPU Interop**: OpenGL ES, Vulkan, and LiteRT share GPU memory strictly via `AHardwareBuffer` (`AHARDWAREBUFFER_FORMAT_R16G16B16A16_FLOAT`) synchronized with native Android fence FDs (`EGL_ANDROID_native_fence_sync` <-> `VK_KHR_external_semaphore_fd`). Never copy pixel arrays across JNI or call `glReadPixels`.
- **Zero-GC Touch Path**: Pass stylus batches (`[x, y, pressure, tilt, orientation, isPredicted]`) from Kotlin to C++ exclusively via pre-allocated direct `ByteBuffer` / `FloatBuffer` (`GetDirectBufferAddress`).
- **Premultiplied Linear Color**: All FBOs and `256x256` `RGBA16F` tiles use premultiplied linear alpha (`ONE, ONE_MINUS_SRC_ALPHA`).

## Professional UX

- **Assume professional users**: Kravation is a studio tool. Never add `Toast` popups, `Snackbar` nags, tutorial overlays, onboarding tours, coach marks, or hand-holding helper text ("how to draw", "try pinching", first-run hints) anywhere in the app. HUD controls stay terse and pro-grade.
- **In-app diagnostics**: Log warnings, errors, and engine diagnostics to the built-in debugger (`KravationDebugger` and the native `DiagRing`) so the artist can Copy or Download a report. Do not pop messages up to the artist.

## Build, Verification & APK Delivery Gate
1. **Shader Validation**: Validate all `.vert`, `.frag`, and `.comp` shaders with `glslangValidator` before building.
2. **Gradle / Native Build**: Run `./gradlew assembleDebug` and fix all CMake, NDK C++20, JNI, and Kotlin errors before completing the turn.
3. **No Local ADB**: Physical stylus and Vulkan front-buffer testing happens on the user's Android tablet outside the cloud VM. Never attempt `adb install` or local device deployment.
4. **APK Delivery via GitHub Releases**:
   - Verify `app/build/outputs/apk/debug/app-debug.apk` is generated.
   - Commit changes cleanly to Git and push the branch to GitHub.
   - Publish or update a draft/prerelease GitHub Release via `gh release` (or by pushing a `v0.X.0-phaseX` tag, which triggers `.github/workflows/android-phase-release.yml` on GitHub Actions to publish `Kravation-PhaseX-debug.apk` onto GitHub Releases) so the user can tap-download and sideload it directly onto their tablet from Chrome, with rollback history per phase.
