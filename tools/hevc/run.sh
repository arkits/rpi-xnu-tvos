#!/bin/bash
# HEVC for the Pi 4's decoder, tested on the Mac: test.c builds the driver's own code with a model of the hardware. Films as
# arguments, or build/clips/hevc-*.mp4 and build/hevc/streams/* (streams.sh fetches those: each a corner of the format).
set -euo pipefail
cd "$(dirname "$0")/../.."
mkdir -p build/hevc
# shellcheck disable=SC2046
clang -std=gnu11 -O2 -g -fsanitize=address,undefined -Wall -Wextra -Wno-parentheses -Wno-missing-field-initializers -o build/hevc/test \
    tools/hevc/test.c tools/hevc/model.c userland/hevc/hevc.c $(pkg-config --cflags --libs libavformat libavcodec libavutil)
clang -std=gnu11 -O2 -g -fsanitize=address,undefined -Wall -Wextra -o build/hevc/columns tools/hevc/columns.c
build/hevc/columns
[ $# -gt 0 ] || set -- build/clips/hevc-*.mp4 $(ls -d build/hevc/streams/* 2>/dev/null || true)
printf '%s\0' "$@" | xargs -0 -n 1 -P "${JOBS:-6}" build/hevc/test ${SEEK:+-s "$SEEK"} ${BACK:+-b}
