#!/bin/bash
# Build libtvpi.dylib for tvOS (arm64, ad-hoc signed: the kernel's AMFI stand-in takes CS_ADHOC code as platform).
# usage: build.sh [OUT]   default: build/userland/libtvpi.dylib
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${1:-$HERE/../../build/userland/libtvpi.dylib}
mkdir -p "$(dirname "$OUT")"
xcrun --sdk appletvos clang -target arm64-apple-tvos26.0 -dynamiclib -fobjc-arc -Os -Wall -Wextra \
  -framework Foundation -framework IOSurface -install_name /usr/local/lib/libtvpi.dylib -o "$OUT" "$HERE/libtvpi.m"
msg=$(codesign -f -s - "$OUT" 2>&1) || { printf '%s\n' "$msg" >&2; exit 1; }
echo "built $OUT"
