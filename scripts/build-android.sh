#!/usr/bin/env bash
# Android APK. Run inside nix-shell.
#   scripts/build-android.sh           debug   -> android/app/build/outputs/apk/debug/app-debug.apk
#   scripts/build-android.sh release   release -> android/app/build/outputs/apk/release/app-release.apk, signed with
#                                      the release key when FPVDROID_KEYSTORE is set, else with the debug key
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
type=${1:-debug}
case $type in
  debug) task=assembleDebug ;;
  release) task=assembleRelease ;;
  *) echo "usage: $0 [debug|release]" >&2; exit 2 ;;
esac
cd "$ROOT/android" && gradle --no-daemon -q "$task"
apk=$ROOT/android/app/build/outputs/apk/$type/app-$type.apk
ls -la "$apk"
if [ "$type" = release ]; then
  apksigner=$(ls "$ANDROID_HOME"/build-tools/*/apksigner | tail -n 1)
  certs=$("$apksigner" verify --print-certs "$apk")
  echo "$certs" | grep -E "certificate (DN|SHA-256)"
  if [ -n "${FPVDROID_KEYSTORE:-}" ] && grep "CN=Android Debug" > /dev/null <<< "$certs"; then
    echo "FPVDROID_KEYSTORE is set, but the APK is signed with the debug key" >&2
    exit 1
  fi
fi
