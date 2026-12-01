#!/usr/bin/env bash
# ==================================================================================================
# Build and launch the CoralAudio iOS AudioSession demo on a simulator.
# ==================================================================================================
# Usage:
#   ./ios/build-simulator.sh                 build, install and launch
#   ./ios/build-simulator.sh --auto-demo     also run the scripted session sequence
#
# Set SIMULATOR_ID=<udid> to pick a simulator; otherwise the first available iPhone is used.
# ==================================================================================================

set -euo pipefail

ROOT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
BUILD_DIR="${BUILD_DIR:-$ROOT_DIR/build/ios-demo}"
BUNDLE_ID="com.coral.audio.sessiondemo"
APP_PATH="$BUILD_DIR/Debug-iphonesimulator/CoralAudioIOSDemo.app"

SIMULATOR_ID="${SIMULATOR_ID:-$(xcrun simctl list devices available | awk -F '[()]' '/iPhone/ { print $2; exit }')}"
if [ -z "${SIMULATOR_ID:-}" ]; then
  echo "No available iPhone simulator was found." >&2
  exit 1
fi

echo "Simulator: $SIMULATOR_ID"
cmake -S "$ROOT_DIR/ios" -B "$BUILD_DIR" -G Xcode \
  -DCMAKE_SYSTEM_NAME=iOS \
  -DCMAKE_OSX_SYSROOT=iphonesimulator \
  -DCMAKE_OSX_ARCHITECTURES=arm64 \
  -DCMAKE_OSX_DEPLOYMENT_TARGET=17.0 \
  -DCMAKE_XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED=NO

cmake --build "$BUILD_DIR" --config Debug

xcrun simctl boot "$SIMULATOR_ID" 2>/dev/null || true
xcrun simctl bootstatus "$SIMULATOR_ID" -b
xcrun simctl terminate "$SIMULATOR_ID" "$BUNDLE_ID" 2>/dev/null || true
xcrun simctl install "$SIMULATOR_ID" "$APP_PATH"

echo "Launching $BUNDLE_ID"
xcrun simctl launch "$SIMULATOR_ID" "$BUNDLE_ID" "$@"
