#!/bin/bash
# Build AVD.videodecoder, VideoToolbox's plug-in for the Pi 4's HEVC decoder (arm64 tvOS, ad-hoc signed).
# usage: build.sh [OUT]   default: build/userland/AVD.videodecoder
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${1:-$HERE/../../build/userland/AVD.videodecoder}
rm -rf "${OUT:?}"; mkdir -p "$(dirname "$OUT")"
xcrun --sdk appletvos clang -target arm64-apple-tvos26.0 -march=armv8-a+crc -bundle -O2 -fvisibility=hidden -Wall -Wextra -Wno-four-char-constants \
  -framework CoreFoundation -framework CoreMedia -framework CoreVideo -framework IOSurface -framework VideoToolbox -o "$OUT" "$HERE/decoder.c" "$HERE/hevc.c"
msg=$(codesign -f -s - "$OUT" 2>&1) || { printf '%s\n' "$msg" >&2; exit 1; }
echo "built $OUT"
