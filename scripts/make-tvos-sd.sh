#!/bin/bash
# Build build/sd/tvos.img (16 GiB HFS+, case-sensitive) from the tvOS IPSW's system volume, and the
# loader's device identity (build/identity/identity.h). No sudo. See docs/TVOS-BRINGUP.md.
# usage: make-tvos-sd.sh            env: SYSVOL (mounted tvOS system volume, default deps/ipsw/extracted/mnt)
#                                        DT (DeviceTree payload, default deps/ipsw/extracted/dt/dt.bin)
set -euo pipefail
source "$(dirname "$0")/env.sh"
S=$RPX_ROOT/build/sd; mkdir -p "$S" "$RPX_ROOT/build/identity"
SYSVOL=${SYSVOL:-$RPX_ROOT/deps/ipsw/extracted/mnt}
DT=${DT:-$RPX_ROOT/deps/ipsw/extracted/dt/dt.bin}
[ -f "$SYSVOL/System/Library/CoreServices/SystemVersion.plist" ] || {
  echo "mount the tvOS system volume first, e.g.:"
  echo "  hdiutil attach -nobrowse -readonly -noverify -owners on -mountpoint $SYSVOL deps/ipsw/extracted/<system>.dmg"
  exit 1; }

# 1. the device identity (Apple data: generated, never committed)
python3 "$RPX_ROOT/tools/mkidentity-tv.py" "$DT" > "$RPX_ROOT/build/identity/identity.h"

# 2. owners of the system volume, for hfs-chown (everything else becomes root:wheel)
(cd "$SYSVOL" && find . \( ! -user 0 -o ! -group 0 \) -print0 | xargs -0 stat -f '%u %g %N') > "$S/owners.txt"
echo "owners.txt: $(wc -l < "$S/owners.txt") entries"

# 3. the image: blank, formatted, filled (decompressed: XNU has no LZFSE/LZVN decmpfs here)
rm -f "$S/tvos.img"; mkfile -n 16g "$S/tvos.img"
D=$(hdiutil attach -imagekey diskimage-class=CRawDiskImage -nomount "$S/tvos.img" | awk '{print $1}' | head -1)
echo "$D" > "$S/disk.dev"
newfs_hfs -J -s -v tvOS "$D" >/dev/null   # journaled: QEMU is always stopped hard
mkdir -p "$S/root"; diskutil mount -mountPoint "$S/root" "$D" >/dev/null
ditto --nopreserveHFSCompression --noacl "$SYSVOL/" "$S/root/"

# 4. first-boot files and the trimmed launchd job cache
"$RPX_ROOT/scripts/prepare-tvos-root.sh" "$S/root"
python3 "$RPX_ROOT/tools/trim-jobs.py" "$S/root" "$@"

# 5. ownership, written into the unmounted volume's catalog
diskutil unmount "$S/root" >/dev/null
hdiutil detach "$D" >/dev/null
python3 "$RPX_ROOT/tools/hfs-chown.py" "$S/tvos.img" "$S/owners.txt" "$S/owners-extra.txt"
echo "done: $S/tvos.img; boot with scripts/boot-tvos.sh"
