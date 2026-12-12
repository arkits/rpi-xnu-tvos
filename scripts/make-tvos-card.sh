#!/bin/bash
# Make a smaller copy of build/sd/tvos.img for a real SD card. tvos.img is 16 GiB because QEMU wants a
# power-of-two card, which does not fit a "16 GB" card (about 14.8-15.9 GB). The copy keeps everything
# that has been added to tvos.img (libtvpi, the first-boot files, apps). No sudo.
# usage: make-tvos-card.sh [size, default 13g]   -> build/sd/tvos-card.img
set -euo pipefail
source "$(dirname "$0")/env.sh"
S=$RPX_ROOT/build/sd
SIZE=${1:-13g}
SRC=$S/tvos.img; DST=$S/tvos-card.img
if pgrep -f "qemu-system-aarch64.*$SRC" >/dev/null; then echo "a QEMU is running on $SRC"; exit 1; fi
if [[ "$(hdiutil info)" == *"$SRC"* ]]; then echo "$SRC is attached; detach it first"; exit 1; fi

SRCMNT=$S/card-src; DSTMNT=$S/card-dst; mkdir -p "$SRCMNT" "$DSTMNT"
cleanup() {
  diskutil unmount "$SRCMNT" >/dev/null 2>&1 || true; diskutil unmount "$DSTMNT" >/dev/null 2>&1 || true
  [ -n "${SD_:-}" ] && hdiutil detach "$SD_" >/dev/null 2>&1 || true
  [ -n "${DD_:-}" ] && hdiutil detach "$DD_" >/dev/null 2>&1 || true
}
trap cleanup EXIT

# 1. the source, read-only, with its real owners visible
SD_=$(hdiutil attach -readonly -nomount -imagekey diskimage-class=CRawDiskImage "$SRC" | awk '{print $1}' | head -1)
mount -t hfs -o rdonly "$SD_" "$SRCMNT"
diskutil enableOwnership "$SRCMNT" >/dev/null 2>&1 || true
(cd "$SRCMNT" && find . \( ! -user 0 -o ! -group 0 \) -print0 | xargs -0 stat -f '%u %g %N') > "$S/card-owners.txt"
echo "owners: $(wc -l < "$S/card-owners.txt") entries that aren't root:wheel"

# 2. the destination: blank, case-sensitive journaled HFS+, no partition map (as tvos.img)
rm -f "$DST"; mkfile -n "$SIZE" "$DST"
DD_=$(hdiutil attach -imagekey diskimage-class=CRawDiskImage -nomount "$DST" | awk '{print $1}' | head -1)
newfs_hfs -J -s -v tvOS "$DD_" >/dev/null
diskutil mount -mountPoint "$DSTMNT" "$DD_" >/dev/null

# 3. the copy (files are already decompressed in tvos.img)
ditto --nopreserveHFSCompression --noacl "$SRCMNT/" "$DSTMNT/"
echo "copied: $(du -sh "$DSTMNT" | cut -f1)"

# 4. ownership, written into the unmounted copy's catalog
diskutil unmount "$DSTMNT" >/dev/null; hdiutil detach "$DD_" >/dev/null; DD_=
python3 "$RPX_ROOT/tools/hfs-chown.py" "$DST" "$S/card-owners.txt"
echo "done: $DST ($SIZE). Write it to the whole card (no partition map), e.g. dd to /dev/rdiskN."
