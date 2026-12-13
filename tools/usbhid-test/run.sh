#!/bin/bash
# Build and run the HID parser test under AddressSanitizer/UBSan on the host.
set -euo pipefail
cd "$(dirname "$0")"
out=${TMPDIR:-/tmp}/usbhid-test
clang -std=c11 -Wall -Wextra -Werror -g -fsanitize=address,undefined -fno-sanitize-recover=all -o "$out" test.c
"$out"
