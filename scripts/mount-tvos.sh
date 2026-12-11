#!/bin/bash
# Attach build/sd/tvos.img to macOS and mount it at build/sd/root (owners ignored). Detach with boot-tvos.sh or:
#   diskutil unmount build/sd/root && hdiutil detach $(cat build/sd/disk.dev)
set -euo pipefail
source "$(dirname "$0")/env.sh"
S=$RPX_ROOT/build/sd
D=$(hdiutil attach -imagekey diskimage-class=CRawDiskImage -nomount "$S/tvos.img" 2>/dev/null | awk '{print $1}' | head -1)
echo "$D" > "$S/disk.dev"; mkdir -p "$S/root"
diskutil mount -mountPoint "$S/root" "$D" >/dev/null && echo "mounted $D at $S/root"
