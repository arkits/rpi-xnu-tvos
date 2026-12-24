#!/bin/bash
# Build TvpiAudio.driver, the audio server's plug-in for the Pi's HDMI sound (arm64 tvOS, ad-hoc signed).
# usage: build.sh [OUT]   default: build/userland/TvpiAudio.driver
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${1:-$HERE/../../build/userland/TvpiAudio.driver}
rm -rf "$OUT"; mkdir -p "$OUT"
cp "$HERE/Info.plist" "$OUT/"
xcrun --sdk appletvos clang -target arm64-apple-tvos26.0 -bundle -Os -Wall -Wextra \
  -framework CoreFoundation -o "$OUT/TvpiAudio" "$HERE/tvpi-audio.c"
msg=$(codesign -f -s - "$OUT" 2>&1) || { printf '%s\n' "$msg" >&2; exit 1; }
echo "built $OUT"
