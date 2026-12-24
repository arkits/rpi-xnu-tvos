#!/bin/bash
# The model of the Pi 4's HEVC decoder for QEMU: build/hevc/libhevcmodel.dylib, with ffmpeg's libraries (brew install ffmpeg).
# The device in QEMU (patches/qemu-pi4-hevc.patch) loads it; without it there is no such hardware there.
set -euo pipefail
cd "$(dirname "$0")"; out=${1:-../../build/hevc}; mkdir -p "$out"
flags=$(pkg-config --cflags --libs libavcodec libavutil 2>/dev/null) || { echo "no libavcodec: QEMU gets no HEVC decoder" >&2; exit 0; }
# shellcheck disable=SC2086
clang -std=gnu11 -O2 -g -Wall -Wextra -Wno-parentheses -Wno-missing-field-initializers -dynamiclib -o "$out/libhevcmodel.dylib" model.c $flags
