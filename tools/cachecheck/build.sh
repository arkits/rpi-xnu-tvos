#!/bin/bash
# Build the cachecheck QEMU plugin against the pinned QEMU source.
set -euo pipefail
cd "$(dirname "$0")"
Q=../../deps/qemu-src/qemu-11.1.4
cc -O2 -Wall -shared -fPIC -undefined dynamic_lookup -I"$Q/include/plugins" \
  $(pkg-config --cflags glib-2.0) cachecheck.c -o cachecheck.dylib
