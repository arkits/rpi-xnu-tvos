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

# 1. the source. A writable attach + diskutil mount replays the journal QEMU left dirty (a read-only
# mount is refused). Mounts hide owners without root, so they are read from the catalog afterwards.
SD_=$(hdiutil attach -imagekey diskimage-class=CRawDiskImage -nomount "$SRC" | awk '{print $1}' | head -1)
diskutil mount -mountPoint "$SRCMNT" "$SD_" >/dev/null

# 2. the destination: blank, case-sensitive journaled HFS+, no partition map (as tvos.img)
rm -f "$DST"; mkfile -n "$SIZE" "$DST"
DD_=$(hdiutil attach -imagekey diskimage-class=CRawDiskImage -nomount "$DST" | awk '{print $1}' | head -1)
newfs_hfs -J -s -v tvOS "$DD_" >/dev/null
diskutil mount -mountPoint "$DSTMNT" "$DD_" >/dev/null

# 3. the copy (files are already decompressed in tvos.img)
# tvOS made some folders mode 000 (container Library dirs, DumpPanic/Keys): open them for the copy,
# then put the modes back on both sides. Sockets are runtime leftovers and are skipped.
python3 - "$SRCMNT" > "$S/card-modes.txt" <<'PY'
import os, stat, sys
root = sys.argv[1]
for d, dirs, files in os.walk(root):          # top-down: open each directory before walking into it
    for n in dirs + files:
        p = os.path.join(d, n); st = os.lstat(p)
        if stat.S_ISLNK(st.st_mode): continue
        need = 0o500 if stat.S_ISDIR(st.st_mode) else 0o400
        if st.st_mode & need != need:
            print('%o %s' % (stat.S_IMODE(st.st_mode), os.path.relpath(p, root)))
            os.chmod(p, stat.S_IMODE(st.st_mode) | need)
PY
ditto --nopreserveHFSCompression "$SRCMNT/" "$DSTMNT/" 2>&1 | grep -v 'Operation not supported on socket' || true
tail -r "$S/card-modes.txt" | while read -r m p; do chmod "$m" "$SRCMNT/$p" "$DSTMNT/$p"; done
echo "modes restored on $(wc -l < "$S/card-modes.txt") locked entries"
echo "copied: $(du -sh "$DSTMNT" | cut -f1)"
diskutil unmount "$SRCMNT" >/dev/null; hdiutil detach "$SD_" >/dev/null; SD_=
python3 "$RPX_ROOT/tools/hfs-chown.py" "$SRC" --dump > "$S/card-owners.txt"

# 4. ownership, written into the unmounted copy's catalog
diskutil unmount "$DSTMNT" >/dev/null; hdiutil detach "$DD_" >/dev/null; DD_=
python3 "$RPX_ROOT/tools/hfs-chown.py" "$DST" "$S/card-owners.txt"
echo "done: $DST ($SIZE). Write it to the whole card (no partition map), e.g. dd to /dev/rdiskN."
