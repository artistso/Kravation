<p align="center">
  <img src="docs/assets/kravation-banner.svg" alt="Kravation — draw, create, explore" width="100%">
</p>

# Kravation

**A work-in-progress drawing studio for Android tablets**, built around stylus input, sparse-tile painting and a honeycomb-inspired Hive interface. Kravation is under active development; features and file formats may change.

[Download an APK](https://github.com/artistso/Kravation/releases) · [Build updates](https://github.com/artistso/Kravation/actions) · [Share feedback](https://github.com/artistso/Kravation/issues) · [Animation architecture](docs/animation-foundation.md) · [Build from source](#build-from-source)

> **Back up your artwork.** Development builds are not production releases. Export important projects as `.artdoc` and keep copies outside the app. Uninstalling Kravation can delete its local projects, and an APK signed with a different key may require uninstalling the previous build.

## What you can use today

- **Drawing workspace:** a stylus-oriented canvas with brushes, color controls, layers, undo/redo and a Hive menu.
- **Painting tools:** layer visibility, opacity and blend controls, plus experimental adjustments and liquify tools.
- **Gallery and files:** create and manage local projects, import/export `.artdoc` archives, and export PNG images.
- **Layer flipbook prototype:** draw and preview a short frame sequence using the painting's existing layers. It includes playback, onion skin, single-frame PNG export and a numbered PNG sequence ZIP.

### Using the flipbook prototype

Open a painting and choose **Hive → Actions → More → Flipbook**. Frames run from the bottom layer to the top. Use **+ Frame** to add a frame, **Play** and **6/12/24 fps** to preview, **Onion** to see the previous frame, **Frame PNG** for the selected frame, or **Frames ZIP** for all frames.

This is deliberately a **layer-backed prototype**, not the planned independent-cel workspace. It uses the painting's layer limits (at most 24, sometimes fewer), supports canvases of up to 96 256×256 tiles, and has no holds, independent animation tracks, audio, camera or video export. Frame PNGs are transparent and include layer opacity; paper, onion skin, masks, clipping and blend modes are not included. A cancelled or failed document-provider copy can leave an incomplete destination.

## Independent-cel animation: in development

The goal is a separate cel-backed animation workspace with saved artwork and a frame-aligned honeycomb timeline—not a long sequence represented as ordinary painting layers. The repository contains experimental timing, cel storage, save-before-switch and Vulkan upload/compositing foundations, but **they are not connected to the app's canvas or UI yet**. Do not put important artwork in the experimental cel store.

See [Animation foundation and integration boundary](docs/animation-foundation.md) for the current design, tests and limitations.

## Install a development build

1. Follow the project's official [Releases page](https://github.com/artistso/Kravation/releases) for announcements, release notes and downloadable APKs. Choose a recent **pre-release**.
2. Expand **Assets**, download the debug `.apk` and install it on a compatible Android device. For example, see [v0.10.19-stroke-fault](https://github.com/artistso/Kravation/releases/tag/v0.10.19-stroke-fault); check the Releases page for newer builds.
3. If updating fails due to a different signing key, **back up projects before removing the existing app**. Uninstalling can remove local project data.

You can also check [GitHub Actions](https://github.com/artistso/Kravation/actions) for the latest build and test status. Open a successful **Android Phase Build & Release APK** run and look under **Artifacts** for `Kravation-debug-apk`, when available. Workflow artifacts may expire and downloading them may require signing in to GitHub. They are development snapshots, which may come from different branches or pull requests—not necessarily official releases or the newest release APK. Check the run's commit, branch and results before testing; use the Releases page for officially published builds.

The current build targets **Android 10 / API 29 or later**, ARM64, Vulkan 1.1 and OpenGL ES 3.2. Hardware support and performance vary. Debug APKs are for development and testing, not production-signed distribution.

## Build from source

### Requirements

- JDK 17
- Android SDK Platform 35 and Build Tools 35.0.0
- Android NDK 27.2.12479018 and CMake 3.22.1
- `glslangValidator` on `PATH`, plus Ninja and the Android SDK command-line tools

Set `ANDROID_HOME` or configure `sdk.dir` in `local.properties`, then run:

```bash
./gradlew testDebugUnitTest
./gradlew assembleDebug
```

The debug APK is written to `app/build/outputs/apk/debug/app-debug.apk`. The build validates Vulkan and GLES shaders with `glslangValidator` and packages generated SPIR-V assets. On a compatible Linux development machine, [`scripts/cloud-android-setup.sh`](scripts/cloud-android-setup.sh) can provision the toolchain; review it before running because it installs packages and modifies shell configuration.

The [Android build workflow](.github/workflows/android-phase-release.yml) also runs native host tests and software-Vulkan validation. These automated tests do **not** replace testing on an Android device, especially for stylus input, graphics interoperability and lifecycle behavior.

## Under the hood

The Android UI uses Kotlin, Jetpack Compose and AndroidX low-latency graphics. Native C++ manages sparse 256×256 premultiplied-linear RGBA16F tiles and Vulkan compositing, with Android hardware buffers and native fences for graphics interop. The painting system and experimental animation store are separate.

## Project status and contributions

Kravation is evolving, and compatibility, stability and performance are not yet guaranteed. **Artists, testers and developers are welcome to help shape the project.**

- [Open an issue](https://github.com/artistso/Kravation/issues) to share ideas, ask questions or report a problem; comment on an existing issue if your feedback is related.
- Try an official pre-release and share your experience. For bugs, include the build version, device model, Android version, steps to reproduce, and what you expected versus what happened. Please remove private information before sharing diagnostics or artwork.
- Review the code, suggest improvements or submit a focused pull request. Developer conventions are documented in [AGENTS.md](AGENTS.md). Contributions and feedback are appreciated, including testing on different Android devices.

For updates, follow the [Releases](https://github.com/artistso/Kravation/releases) and [Actions](https://github.com/artistso/Kravation/actions) pages.

No license file is currently included in this repository. Contact the project owner before redistributing or reusing the code.
