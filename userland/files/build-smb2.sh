#!/bin/bash
# Build libsmb2 (SMB 2 and 3, LGPL 2.1, github.com/sahlberg/libsmb2) as a static library, if it isn't there already.
# usage: build-smb2.sh [SDK TARGET OUT]   default: appletvos arm64-apple-tvos26.0 deps/libsmb2/tvos/libsmb2.a
# Its AES is the portable one (no HAVE_COMMONCRYPTO...): the Pi 4 has no AES instructions, and Apple's library uses them,
# each one a trap that the kernel emulates.
set -euo pipefail
V=7.0.0
SHA=494c238c7b067781d5ceaa89bb588add88d3e6ad3733fb1f65d296ac23fc5590
D=$(cd "$(dirname "$0")/../.." && pwd)/deps/libsmb2
SDK=${1:-appletvos}; TARGET=${2:-arm64-apple-tvos26.0}; OUT=${3:-$D/tvos/libsmb2.a}
[ ! -f "$OUT" ] || exit 0
mkdir -p "$D" "$(dirname "$OUT")"; cd "$D"
S=$D/libsmb2-libsmb2-$V
if [ ! -d "$S" ]; then
  [ -f libsmb2-$V.tar.gz ] || curl -fL -o libsmb2-$V.tar.gz https://github.com/sahlberg/libsmb2/archive/refs/tags/libsmb2-$V.tar.gz
  echo "$SHA  libsmb2-$V.tar.gz" | shasum -a 256 -c - >/dev/null
  tar xf libsmb2-$V.tar.gz
fi
O=$(mktemp -d "$D/obj.XXXXXX"); trap 'rm -rf "$O"' EXIT
cd "$O"
xcrun --sdk "$SDK" clang -target "$TARGET" -O2 -w -DHAVE_CONFIG_H -D_U_= -I"$S/include" -I"$S/include/apple" -I"$S/include/smb2" \
  -I"$S/lib" -c $(ls "$S"/lib/*.c | grep -v 'krb5-wrapper')
xcrun ar -rcs "$O/libsmb2.a" ./*.o && mv "$O/libsmb2.a" "$OUT"
