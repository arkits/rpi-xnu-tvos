#!/bin/bash
# userland/eagl/boxes.h by itself, on the Mac: random boxes, and nothing added may be missing from what is kept.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
clang -O2 -Wall -Wextra -fsanitize=address,undefined -I"$root/userland/eagl" -o "$t/boxes" "$root/userland/eagl/test/boxes_test.c"
"$t/boxes"
