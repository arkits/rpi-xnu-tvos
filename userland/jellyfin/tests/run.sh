#!/bin/bash
# Build jelly-test for the Mac (build/jelly-test) and run it with the arguments given (see jelly-test.m).
set -euo pipefail
H=$(cd "$(dirname "$0")" && pwd); R=$(cd "$H/../../.." && pwd); mkdir -p "$R/build"
xcrun clang -target arm64-apple-macos14.0 -fobjc-arc -Os -Wall -Wextra -framework Foundation -o "$R/build/jelly-test" \
  "$H/jelly-test.m" "$H/../api.m"
"$R/build/jelly-test" "$@"
