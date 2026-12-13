#!/bin/bash
# Test USB disk access, using a temporary QEMU write overlay and no SD card.
set -euo pipefail
source "$(dirname "$0")/env.sh"
img=${1:-$RPX_ROOT/build/usb-only/pi4-tvos-usb.img}
out=$RPX_ROOT/build/qemu-usb-root
mkdir -p "$out"
[ -s "$img" ] || { echo "Missing disk image: $img" >&2; exit 1; }
mkfile -n 4k "$out/empty.img"
make -C "$XOP/loader" BUILD_DIR="$out/obj" PI4_SINGLE_CORE=0 TEST_ENTROPY=1 \
  ROOT_IMAGE="$out/empty.img" ROOTDEV=sd0 IDENTITY="$RPX_ROOT/build/identity/identity.h" \
  BOOTARGS="-v usbroot=2 vnet=0 launchd_unsecure_cache=1 slto_us=1000000 tlto_us=1000000" \
  SWIFTC="$SWIFTC" LLD="$LLD" OBJCOPY="$OBJCOPY" all >"$out/make.log" 2>&1
export RPX_XHCI=1 RPX_GIC_SECURITY=1 RPX_RASPI4B_REV=0xc03114
export QEMU_EXTRA="-m 4G -drive if=none,id=stick,format=raw,snapshot=on,file=$img -device usb-storage,bus=usb-bus.1,drive=stick"
SETTLE=18 QEMU_OUT="$out" "$RPX_ROOT/scripts/qemu-run.sh" \
  'HeadBoard.*created surface.*400x240\|panic(cpu\|usbroot: event timeout' 720 "$out/obj/loader.img"
grep -F 'usbroot: HFSX at LBA 524288' "$out/serial.log"
grep -F 'hfs: mounted tvOS' "$out/serial.log"
grep -F 'exec: PineBoard' "$out/serial.log"
grep 'HeadBoard.*created surface.*400x240' "$out/serial.log"
if grep -q 'panic(cpu' "$out/serial.log"; then exit 1; fi
