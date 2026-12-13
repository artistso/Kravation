# Kravation — Agent Guidelines

## Environment & Toolchain

- **Cloud Build Environment**: Google-managed `linux-x86_64` container cross-compiling `arm64-v8a` for an Android tablet.
- **Automated Setup**: `.agents/environment.json` runs `bash scripts/cloud-android-setup.sh`, which ensures `ANDROID_HOME` (`/opt/android-sdk`), Android SDK 35 (`platforms;android-35`, `build-tools;35.0.0`), NDK `27.2.12479018`, CMake `3.22.1`, `ninja`, and `glslangValidator` (`glslang-tools`) are installed and writes `local.properties`.
- **No Host-Architecture Overrides**: Because builds run on standard `x86_64` Linux while cross-compiling `abiFilters += listOf("arm64-v8a")`, do **not** add `android.aapt2FromMavenOverride` or ARM64-host NDK workarounds. Keep standard `ndkVersion = "27.2.12479018"` in `app/build.gradle.kts`.

## Build, Verification & APK Delivery Gate

1. **Shader Validation**: Validate all `.vert`, `.frag`, and `.comp` shaders with `glslangValidator` before building.
2. **Gradle / Native Build**: Run `./gradlew assembleDebug` and fix all CMake, NDK C++20, JNI, and Kotlin errors before completing the turn.
3. **No Local ADB**: Physical stylus and Vulkan front-buffer testing happens on the user's Android tablet outside the cloud VM. Never attempt `adb install` or local device deployment.
4. **APK Delivery via GitHub Releases**:
   - Verify `app/build/outputs/apk/debug/app-debug.apk` is generated.
   - Commit changes cleanly to Git and push the branch to GitHub.
   - Publish or update a draft/prerelease GitHub Release via `gh release` attaching the phase APK (e.g., `Kravation-PhaseX-debug.apk`) so the user can tap-download and sideload it directly onto their tablet from Chrome, with rollback history per phase.
