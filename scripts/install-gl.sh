#!/bin/bash
# Put the OpenGL ES pieces into a tvOS root that exists already: Mesa (libOSMesa.8.dylib), its test (tvpi-gltest),
# libtvpi, which starts the test once after each boot, and libtvpi-gl (userland/eagl: the window server on OpenGL ES,
# used only with the boot-arg exec_env=backboardd:TVPI_GL=...). scripts/build-mesa.sh builds the first two. With them
# go the audio server's plug-in for the HDMI sound (userland/audio) and VideoToolbox's for the HEVC decoder (userland/hevc).
# Last, launchd's list of daemons is written again (tools/trim-jobs.py), if that changed; TRIM= leaves it alone.
# usage: install-gl.sh ROOT      a mounted tvOS volume (the USB stick's: /Volumes/tvOS)
#        install-gl.sh IMAGE     a disk image whose second partition is the tvOS root (build/usb-only/pi4-tvos-usb.img)
# A file that is there already and the same is left alone.
set -euo pipefail
source "$(dirname "$0")/env.sh"
T=${1:?usage: install-gl.sh ROOT|IMAGE}
U=$RPX_ROOT/build/userland
"$RPX_ROOT/userland/libtvpi/build.sh" "$U/libtvpi.dylib" >/dev/null
"$RPX_ROOT/userland/audio/build.sh" "$U/TvpiAudio.driver" >/dev/null
"$RPX_ROOT/userland/hevc/build.sh" "$U/AVD.videodecoder" >/dev/null
if [ -f "$U/libOSMesa.8.dylib" ]; then quiet "$RPX_ROOT/userland/eagl/build.sh" "$U/libtvpi-gl.dylib"; fi
for f in libOSMesa.8.dylib tvpi-gltest libtvpi.dylib libtvpi-gl.dylib; do
  [ -f "$U/$f" ] || { echo "missing $U/$f: run scripts/build-mesa.sh" >&2; exit 1; }
done
disk=
if [ -f "$T" ]; then
  if pgrep -f "qemu-system-aarch64.*$(basename "$T")" >/dev/null; then echo "a QEMU is running on $T: stop it first" >&2; exit 1; fi
  disk=$(hdiutil attach -nomount -imagekey diskimage-class=CRawDiskImage "$T" | awk 'NR==1{print $1}')
  [[ $disk =~ ^/dev/disk[0-9]+$ ]] || exit 1
  R=$(mktemp -d "$RPX_ROOT/build/gl-root.XXXXXX")
  trap 'diskutil unmount "$R" >/dev/null 2>&1 || true; hdiutil detach "$disk" >/dev/null || true; rmdir "$R" 2>/dev/null || true' EXIT
  diskutil mount -mountPoint "$R" "${disk}s2" >/dev/null
else
  R=$T
fi
[ -f "$R/System/Library/CoreServices/SystemVersion.plist" ] || { echo "no tvOS root at $R" >&2; exit 1; }
put() {
  mkdir -p "$R/$2"
  if cmp -s "$U/$1" "$R/$2/$1"; then echo "  $2/$1: the same"; else cp -X "$U/$1" "$R/$2/$1"; chmod 755 "$R/$2/$1"; echo "  $2/$1: installed"; fi
}
put libOSMesa.8.dylib usr/local/lib
[ -f "$U/libOSMesa.8.syms" ] && put libOSMesa.8.syms usr/local/lib
put libtvpi.dylib usr/local/lib
put libtvpi-gl.dylib usr/local/lib
put tvpi-gltest usr/local/bin
put AVD.videodecoder System/Library/VideoDecoders
HAL=System/Library/Audio/Plug-Ins/HAL/TvpiAudio.driver
if diff -rq "$U/TvpiAudio.driver" "$R/$HAL" >/dev/null 2>&1; then echo "  $HAL: the same"; else
  rm -rf "${R:?}/$HAL"; cp -RX "$U/TvpiAudio.driver" "$R/$HAL"; echo "  $HAL: installed"
fi
# which daemons run (the original list is kept next to it, launchd.plist.orig)
[ -n "${TRIM-yes}" ] && python3 "$RPX_ROOT/tools/trim-jobs.py" "$R" | sed 's/^/  /'
sync
echo "installed into $T"
