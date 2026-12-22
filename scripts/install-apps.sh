#!/bin/bash
# Put our tvOS apps (userland/apps.sh) into a tvOS root that exists already, without the rest of prepare-tvos-root.sh.
# usage: install-apps.sh ROOT      a mounted tvOS volume (the USB stick's: /Volumes/tvOS)
#        install-apps.sh IMAGE     a disk image whose second partition is the tvOS root (build/usb-only/pi4-tvos-usb.img)
# env: TVOS_APPS="hello debug": only these. The next boot takes a few seconds more: tvOS lists its apps again.
set -euo pipefail
source "$(dirname "$0")/env.sh"
source "$RPX_ROOT/userland/apps.sh"
T=${1:?usage: install-apps.sh ROOT|IMAGE}
build_tvos_apps
disk=
if [ -f "$T" ]; then
  if pgrep -f "qemu-system-aarch64.*$(basename "$T")" >/dev/null; then echo "a QEMU is running on $T: stop it first" >&2; exit 1; fi
  disk=$(hdiutil attach -nomount -imagekey diskimage-class=CRawDiskImage "$T" | awk 'NR==1{print $1}')
  [[ $disk =~ ^/dev/disk[0-9]+$ ]] || { echo "cannot attach $T" >&2; exit 1; }
  R=$(mktemp -d "$RPX_ROOT/build/apps-root.XXXXXX")
  trap 'diskutil unmount "$R" >/dev/null 2>&1 || true; hdiutil detach "$disk" >/dev/null || true; rmdir "$R" 2>/dev/null || true' EXIT
  diskutil mount -mountPoint "$R" "${disk}s2" >/dev/null
else
  R=$T
fi
[ -f "$R/System/Library/CoreServices/SystemVersion.plist" ] || { echo "no tvOS root at $R" >&2; exit 1; }
install_tvos_apps "$R"
refresh_tvos_app_list "$R"
sync
echo "installed into $T:" $(tvos_app_bundles)
