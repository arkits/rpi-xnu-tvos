#!/bin/bash
# The kernel's display lists for films against QEMU's model of the Pi 4's display controller, on the Mac: some seconds.
set -euo pipefail
source "$(dirname "$0")/../../scripts/env.sh"
out=${TMPDIR:-/tmp}/hvsfilm-test.$$; trap 'rm -f "$out"' EXIT
clang -O2 -Wall -Wno-unused-function -I"$XOP/xnu/iokit/Kernel" -I"$RPX_ROOT/deps/qemu-src/qemu-11.1.4/hw/arm" -o "$out" "$RPX_ROOT/tools/hvsfilm/test.c"
"$out"
