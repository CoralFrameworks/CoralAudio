#!/usr/bin/env bash
# ==================================================================================================
# Build the CoralAudio Android AudioSession demo.
# ==================================================================================================
# Usage:
#   ./android/build.sh                 build the debug APK
#   ./android/build.sh --install       build, install on the connected device and launch
#   ./android/build.sh --install --auto-demo
#                                      also run the scripted session sequence
#
# ANDROID_HOME defaults to ~/Library/Android/sdk when it is not set. JAVA_HOME defaults to Android
# Studio's bundled JBR when it is installed.
# ==================================================================================================

set -euo pipefail

ROOT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
ANDROID_DIR="$ROOT_DIR/android"
APK="$ANDROID_DIR/app/build/outputs/apk/debug/app-debug.apk"

if [ -z "${ANDROID_HOME:-}" ]; then
  if [ -d "$HOME/Library/Android/sdk" ]; then
    ANDROID_HOME="$HOME/Library/Android/sdk"
  else
    echo "ANDROID_HOME is not set and ~/Library/Android/sdk does not exist." >&2
    exit 1
  fi
fi
export ANDROID_HOME
export ANDROID_SDK_ROOT="$ANDROID_HOME"

if [ -z "${JAVA_HOME:-}" ] && [ -d "/Applications/Android Studio.app/Contents/jbr/Contents/Home" ]; then
  export JAVA_HOME="/Applications/Android Studio.app/Contents/jbr/Contents/Home"
fi

cd "$ANDROID_DIR"
if command -v gradle >/dev/null 2>&1; then
  gradle assembleDebug
else
  ./gradlew assembleDebug
fi

if [ "${1:-}" = "--install" ] || [ "${2:-}" = "--install" ]; then
  ADB="$ANDROID_HOME/platform-tools/adb"
  "$ADB" install -r "$APK"
  "$ADB" shell am force-stop com.coral.audio.demo || true
  if [ "${1:-}" = "--auto-demo" ] || [ "${2:-}" = "--auto-demo" ]; then
    "$ADB" shell am start -n com.coral.audio.demo/.MainActivity --ez auto_demo true
  else
    "$ADB" shell am start -n com.coral.audio.demo/.MainActivity
  fi
fi
