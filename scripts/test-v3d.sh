#!/bin/bash
# Test the GPU driver's first steps (iokit/Kernel/MiniV3D.cpp) on QEMU, against the V3D model of
# patches/qemu-pi4-v3d.patch: power and bridges, ident registers, the MMU's page table, two TFU copies.
# The model is this project's reading of Linux's and Mesa's sources, not Broadcom's hardware: a pass here says
# the driver does what it means to, and only a Pi says that the meaning is right.
# V3D_BREAK=1 (the bridges not started) or 2 (the TFU's destination read-only) makes the driver do a step wrong:
# the run must then end in FAIL.
# Results: build/qemu-v3d/serial.log
set -euo pipefail
source "$(dirname "$0")/env.sh"
img=${1:-$RPX_ROOT/build/usb-only/pi4-tvos-usb.img}
out=$RPX_ROOT/build/qemu-v3d
mkdir -p "$out"; rm -f "$out"/{serial.log,m.sock,serial.sock}
[ -s "$img" ] || { echo "Missing disk image: $img" >&2; exit 1; }
mkfile -n 4k "$out/empty.img"
make -C "$XOP/loader" BUILD_DIR="$out/obj" PI4_SINGLE_CORE=0 TEST_ENTROPY=1 \
  ROOT_IMAGE="$out/empty.img" ROOTDEV=sd0 IDENTITY="$RPX_ROOT/build/identity/identity.h" \
  BOOTARGS="-v usbroot=2 vnet=0 launchd_unsecure_cache=1 slto_us=1000000 tlto_us=1000000 v3d_wait=${V3D_WAIT:-5} v3d_break=${V3D_BREAK:-0} ${V3D_ARGS:-}" \
  SWIFTC="$SWIFTC" LLD="$LLD" OBJCOPY="$OBJCOPY" all >"$out/make.log" 2>&1
export RPX_XHCI=1 RPX_GIC_SECURITY=1 RPX_RASPI4B_REV=0xc03114
M=$out/m.sock; L=$out/serial.log
"$QEMU" -M raspi4b -kernel "$out/obj/loader.img" -dtb "$XOP/loader/firmware/bcm2711-rpi-4-b.dtb" -m 4G \
  -display none -chardev socket,id=ser0,path="$out/serial.sock",server=on,wait=off,logfile="$L" \
  -serial chardev:ser0 -monitor unix:"$M",server,nowait \
  -drive if=none,id=stick,format=raw,snapshot=on,file="$img" -device usb-storage,bus=usb-bus.1,port=1,drive=stick \
  < /dev/null > "$out/qemu.out" 2>&1 &
Q=$!
trap 'kill $Q 2>/dev/null || true' EXIT
end=$((SECONDS + ${TIMEOUT:-600}))
until grep -a -q 'v3d: PASS\|v3d: FAIL\|v3d: off\|panic(cpu' "$L" 2>/dev/null; do
  [ $SECONDS -lt $end ] && kill -0 $Q 2>/dev/null || { echo "timed out waiting for the v3d: lines"; break; }
  sleep 1
done
sleep 2
printf 'quit\n' | nc -U -w 2 "$M" >/dev/null 2>&1 || true
wait $Q 2>/dev/null || true
grep -a 'v3d:' "$L" || true
grep -a 'bcm2711_v3d' "$out/qemu.out" || true
grep -a -q 'panic(cpu' "$L" && { echo "PANIC"; grep -a -A12 'panic(cpu' "$L" | head -30; echo FAIL; exit 1; }
grep -a -q 'v3d: PASS' "$L" && echo "PASS" || { echo "FAIL"; exit 1; }
