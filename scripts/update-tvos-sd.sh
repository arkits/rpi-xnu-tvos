#!/bin/bash
# Re-apply our changes to an existing build/sd/tvos.img: first-boot files, libtvpi, the trimmed job cache.
# Ownership is fixed for those files only (hfs-chown --keep): what tvOS itself wrote keeps its owners.
# usage: update-tvos-sd.sh [trim-jobs.py options, e.g. --verbose com.apple.backboardd,com.apple.PineBoard]
set -euo pipefail
source "$(dirname "$0")/env.sh"
# never while a QEMU has the image open: macOS and the guest would both write the volume
if pgrep -f "qemu-system-aarch64.*tvos.img" >/dev/null; then echo "a QEMU is running on tvos.img: stop it first"; exit 1; fi
S=$RPX_ROOT/build/sd
[[ "$(mount)" == *"$S/root"* ]] || "$RPX_ROOT/scripts/mount-tvos.sh" >/dev/null
"$RPX_ROOT/scripts/prepare-tvos-root.sh" "$S/root"
python3 "$RPX_ROOT/tools/trim-jobs.py" "$S/root" "$@"
printf '0 0 ./System/Library/xpc/launchd.plist\n0 0 ./System/Library/xpc/launchd.plist.orig\n' >> "$S/owners-extra.txt"
diskutil unmount "$S/root" >/dev/null
hdiutil detach "$(cat "$S/disk.dev")" >/dev/null
python3 "$RPX_ROOT/tools/hfs-chown.py" "$S/tvos.img" "$S/owners-extra.txt" --keep
