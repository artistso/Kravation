#!/usr/bin/env bash
# scripts/cloud-android-setup.sh — Idempotent Android SDK, NDK 27, CMake, and SPIR-V setup
# Runs automatically in Antigravity Web Remote Agents via .agents/environment.json
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

NDK_VERSION="27.2.12479018"
CMAKE_VERSION="3.22.1"
COMPILE_SDK="35"
BUILD_TOOLS_VERSION="35.0.0"

# 1. Install missing system tools (non-interactive, idempotent)
APT_PACKAGES=()
command -v glslangValidator >/dev/null 2>&1 || APT_PACKAGES+=("glslang-tools")
command -v ninja >/dev/null 2>&1 || APT_PACKAGES+=("ninja-build")
command -v unzip >/dev/null 2>&1 || APT_PACKAGES+=("unzip")
command -v wget >/dev/null 2>&1 || APT_PACKAGES+=("wget")
command -v java >/dev/null 2>&1 || APT_PACKAGES+=("openjdk-17-jdk")

if [ "${#APT_PACKAGES[@]}" -gt 0 ]; then
  echo "[cloud-android-setup] Installing system packages: ${APT_PACKAGES[*]}"
  export DEBIAN_FRONTEND=noninteractive
  sudo apt-get update -qq
  sudo apt-get install -y -qq "${APT_PACKAGES[@]}"
fi

# 2. Locate or bootstrap Android SDK (supports Antigravity /opt/android-sdk & GitHub Actions $ANDROID_HOME)
find_sdkmanager() {
  local root="$1"
  if [ -x "$root/cmdline-tools/latest/bin/sdkmanager" ]; then
    echo "$root/cmdline-tools/latest/bin/sdkmanager"
    return 0
  fi
  for candidate in "$root"/cmdline-tools/*/bin/sdkmanager; do
    if [ -x "$candidate" ]; then
      echo "$candidate"
      return 0
    fi
  done
  return 1
}

SDKMANAGER=""
if [ -n "${ANDROID_HOME:-}" ] && SDKMANAGER="$(find_sdkmanager "$ANDROID_HOME")"; then
  export ANDROID_HOME
elif SDKMANAGER="$(find_sdkmanager "/opt/android-sdk")"; then
  export ANDROID_HOME="/opt/android-sdk"
else
  export ANDROID_HOME="${ANDROID_HOME:-$HOME/android-sdk}"
  CMDLINE_TOOLS="$ANDROID_HOME/cmdline-tools/latest"
  if [ ! -x "$CMDLINE_TOOLS/bin/sdkmanager" ]; then
    echo "[cloud-android-setup] Bootstrapping Android cmdline-tools in $ANDROID_HOME"
    mkdir -p "$ANDROID_HOME/cmdline-tools"
    TMP_DIR="$(mktemp -d)"
    trap 'rm -rf "$TMP_DIR"' EXIT
    wget -q "https://dl.google.com/android/repository/commandlinetools-linux-11076708_latest.zip" -O "$TMP_DIR/cmdline.zip"
    unzip -q "$TMP_DIR/cmdline.zip" -d "$TMP_DIR/extract"
    rm -rf "$CMDLINE_TOOLS"
    mv "$TMP_DIR/extract/cmdline-tools" "$CMDLINE_TOOLS"
  fi
  SDKMANAGER="$CMDLINE_TOOLS/bin/sdkmanager"
fi

export ANDROID_SDK_ROOT="$ANDROID_HOME"
export ANDROID_NDK_HOME="$ANDROID_HOME/ndk/$NDK_VERSION"

# 3. Install missing Android SDK/NDK/CMake packages
MISSING_SDK_PACKAGES=()
[ -x "$ANDROID_HOME/platform-tools/adb" ] || MISSING_SDK_PACKAGES+=("platform-tools")
[ -d "$ANDROID_HOME/platforms/android-$COMPILE_SDK" ] || MISSING_SDK_PACKAGES+=("platforms;android-$COMPILE_SDK")
[ -d "$ANDROID_HOME/build-tools/$BUILD_TOOLS_VERSION" ] || MISSING_SDK_PACKAGES+=("build-tools;$BUILD_TOOLS_VERSION")
[ -f "$ANDROID_HOME/ndk/$NDK_VERSION/source.properties" ] || MISSING_SDK_PACKAGES+=("ndk;$NDK_VERSION")
[ -x "$ANDROID_HOME/cmake/$CMAKE_VERSION/bin/cmake" ] || MISSING_SDK_PACKAGES+=("cmake;$CMAKE_VERSION")

if [ "${#MISSING_SDK_PACKAGES[@]}" -gt 0 ]; then
  echo "[cloud-android-setup] Installing Android SDK packages: ${MISSING_SDK_PACKAGES[*]}"
  yes | "$SDKMANAGER" --sdk_root="$ANDROID_HOME" --licenses >/dev/null 2>&1 || true
  "$SDKMANAGER" --sdk_root="$ANDROID_HOME" "${MISSING_SDK_PACKAGES[@]}"
fi

# 4. Persist environment variables in ~/.bashrc for non-interactive shells
if [ -f "$HOME/.bashrc" ]; then
  sed -i '/case \$- in/,/esac/d' "$HOME/.bashrc" 2>/dev/null || true
else
  touch "$HOME/.bashrc"
fi

add_bashrc_line() {
  local line="$1"
  grep -qxF "$line" "$HOME/.bashrc" || echo "$line" >> "$HOME/.bashrc"
}

add_bashrc_line "export ANDROID_HOME=\"$ANDROID_HOME\""
add_bashrc_line "export ANDROID_SDK_ROOT=\"$ANDROID_HOME\""
add_bashrc_line "export ANDROID_NDK_HOME=\"$ANDROID_NDK_HOME\""
add_bashrc_line "export PATH=\"\$ANDROID_HOME/cmdline-tools/latest/bin:\$ANDROID_HOME/platform-tools:\$ANDROID_HOME/cmake/$CMAKE_VERSION/bin:\$PATH\""

# 5. Point Gradle to the container's Android SDK
cat > "$REPO_ROOT/local.properties" <<EOF
sdk.dir=$ANDROID_HOME
EOF

echo "[cloud-android-setup] Ready (ANDROID_HOME=$ANDROID_HOME, NDK=$NDK_VERSION, CMake=$CMAKE_VERSION)"
