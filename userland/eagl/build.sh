#!/bin/bash
# Build libtvpi-gl.dylib for tvOS: OpenGL ES behind EAGLContext for CoreAnimation's window server (eagl.c, from
# HakiOS), the window server switched to it (window_server.c), on Mesa's libOSMesa (scripts/build-mesa.sh first).
# usage: build.sh [OUT]   default: build/userland/libtvpi-gl.dylib
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT=${1:-$ROOT/build/userland/libtvpi-gl.dylib}
MESA=$ROOT/build/userland/libOSMesa.8.dylib
XML=${GL_XML:-$ROOT/deps/mesa/mesa-25.0.7/src/mapi/glapi/registry/gl.xml}
[ -f "$MESA" ] && [ -f "$XML" ] || { echo "no $MESA or $XML: run scripts/build-mesa.sh" >&2; exit 1; }
OBJ=$ROOT/build/userland/eagl-obj
mkdir -p "$OBJ" "$(dirname "$OUT")"
# the gl* functions Mesa's library has, and the table CoreAnimation calls them through
xcrun nm -gU "$MESA" | awk '{print $3}' | sed -n 's/^_\(gl[A-Z]\)/\1/p' > "$OBJ/exported-gl.txt"
python3 "$HERE/mkeagl.py" "$HERE/eagl_slots.txt" "$XML" "$OBJ/exported-gl.txt" "$HERE/eagl.c" > "$OBJ/eagl_gen.h" 2> "$OBJ/mkeagl.log" \
  || { cat "$OBJ/mkeagl.log" >&2; exit 1; }
cat "$OBJ/mkeagl.log"
xcrun --sdk appletvos clang -target arm64-apple-tvos26.0 -dynamiclib -Os -Wall -Wextra -Wno-unused-parameter \
  -I"$OBJ" -I"$HERE" -framework CoreFoundation -framework IOSurface -lobjc \
  -install_name /usr/local/lib/libtvpi-gl.dylib -o "$OUT" \
  "$HERE/eagl.c" "$HERE/gl_osmesa.c" "$HERE/window_server.c" "$HERE/glprof.c" "$MESA"
msg=$(codesign -f -s - "$OUT" 2>&1) || { printf '%s\n' "$msg" >&2; exit 1; }
echo "built $OUT"
