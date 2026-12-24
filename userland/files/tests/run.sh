#!/bin/bash
# Build smb-test for the Mac (build/smb-test) and run it with the arguments given; without any, the checks that need no server.
set -euo pipefail
H=$(cd "$(dirname "$0")" && pwd); R=$(cd "$H/../../.." && pwd)
"$H/../build-smb2.sh" macosx arm64-apple-macos14.0 "$R/deps/libsmb2/macos/libsmb2.a"
mkdir -p "$R/build"
xcrun clang -target arm64-apple-macos14.0 -fobjc-arc -Os -Wall -Wextra -isystem "$R/deps/libsmb2/libsmb2-libsmb2-7.0.0/include" \
  -framework Foundation -o "$R/build/smb-test" "$H/smb-test.m" "$H/../smb.m" "$H/../find.m" "$R/deps/libsmb2/macos/libsmb2.a"
"$R/build/smb-test" "$@"
