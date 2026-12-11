#!/bin/bash
# Attach build/sd/tvos.img to macOS and mount it at build/sd/root (owners ignored). Detach with boot-tvos.sh or:
#   diskutil unmount build/sd/root && hdiutil detach $(cat build/sd/disk.dev)
set -euo pipefail
source "$(dirname "$0")/env.sh"
# never while a QEMU has the image open: macOS and the guest would both write the volume
if pgrep -f "qemu-system-aarch64.*tvos.img" >/dev/null; then echo "a QEMU is running on tvos.img: stop it first"; exit 1; fi
S=$RPX_ROOT/build/sd
D=$(hdiutil attach -imagekey diskimage-class=CRawDiskImage -nomount "$S/tvos.img" 2>/dev/null | awk '{print $1}' | head -1)
echo "$D" > "$S/disk.dev"; mkdir -p "$S/root"
diskutil mount -mountPoint "$S/root" "$D" >/dev/null && echo "mounted $D at $S/root"
