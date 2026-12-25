#!/bin/bash
# Build the Mac test window (mac.m). usage: build-mac.sh OUT
set -euo pipefail
cd "$(dirname "$0")"
clang -fobjc-arc -g -Wall -Wextra ${SAN:-} -mmacosx-version-min=15.0 -o "$1" "$PWD/mac.m" ../mse.m -framework Cocoa -framework WebKit -framework QuartzCore \
  -framework AVFoundation -framework AudioToolbox -framework CoreMedia -framework CoreImage -framework CoreVideo
