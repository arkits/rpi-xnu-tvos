#!/bin/bash
# Test the USB keyboard (bsd/dev/arm/bcm_usb_kbd.h) on QEMU: tvOS from the USB stick image, a USB hub with a
# keyboard behind it, as on a Pi 4 (where every USB 2.0/1.1 device is behind the VL805's hub; QEMU's hub is full
# speed, so the transaction-translator path is the one part not covered). Keys are typed through QEMU's monitor
# (sendkey), then the keyboard is unplugged and plugged back in, and typed into again.
# Results: build/qemu-usb-kbd/{serial.log,home.png,right.png,replug.png}
set -euo pipefail
source "$(dirname "$0")/env.sh"
img=${1:-$RPX_ROOT/build/usb-only/pi4-tvos-usb.img}
out=$RPX_ROOT/build/qemu-usb-kbd
mkdir -p "$out"; rm -f "$out"/{serial.log,*.ppm,*.png,m.sock,serial.sock}
[ -s "$img" ] || { echo "Missing disk image: $img" >&2; exit 1; }
mkfile -n 4k "$out/empty.img"
make -C "$XOP/loader" BUILD_DIR="$out/obj" PI4_SINGLE_CORE=0 TEST_ENTROPY=1 \
  ROOT_IMAGE="$out/empty.img" ROOTDEV=sd0 IDENTITY="$RPX_ROOT/build/identity/identity.h" \
  BOOTARGS="-v usbroot=2 vnet=0 launchd_unsecure_cache=1 slto_us=1000000 tlto_us=1000000" \
  SWIFTC="$SWIFTC" LLD="$LLD" OBJCOPY="$OBJCOPY" all >"$out/make.log" 2>&1
export RPX_XHCI=1 RPX_GIC_SECURITY=1 RPX_RASPI4B_REV=0xc03114
M=$out/m.sock; L=$out/serial.log
"$QEMU" -M raspi4b -kernel "$out/obj/loader.img" -dtb "$XOP/loader/firmware/bcm2711-rpi-4-b.dtb" -m 4G \
  -display none -chardev socket,id=ser0,path="$out/serial.sock",server=on,wait=off,logfile="$L" \
  -serial chardev:ser0 -monitor unix:"$M",server,nowait \
  -drive if=none,id=stick,format=raw,snapshot=on,file="$img" -device usb-storage,bus=usb-bus.1,port=1,drive=stick \
  -device usb-hub,bus=usb-bus.1,port=2,id=hub1 -device usb-kbd,bus=usb-bus.1,port=2.1,id=kbd1 \
  < /dev/null > "$out/qemu.out" 2>&1 &
Q=$!
trap 'kill $Q 2>/dev/null || true' EXIT
mon() { printf '%s\n' "$1" | nc -U -w 2 "$M" >/dev/null 2>&1 || true; }
shot() { mon "screendump $out/$1.ppm"; sleep 1; sips -s format png "$out/$1.ppm" --out "$out/$1.png" >/dev/null 2>&1; }
wait_for() { # pattern timeout_s
  local end=$((SECONDS + $2))
  until grep -a -q -- "$1" "$L" 2>/dev/null; do
    [ $SECONDS -lt $end ] && kill -0 $Q 2>/dev/null || { echo "timed out waiting for: $1"; return 1; }
    sleep 1
  done
}
changed() { # NAME BEFORE: a picture NAME, as soon as it is another one than BEFORE, or after 40 s
  local end=$((SECONDS + 40))
  sleep 4; shot "$1"
  while cmp -s "$out/$1.ppm" "$out/$2.ppm" && [ $SECONDS -lt $end ]; do sleep 2; shot "$1"; done
  sleep 3; shot "$1"              # (the end of the movement)
}
fail=0
wait_for 'usbkbd: keyboard on port' 600 || fail=1
wait_for 'HeadBoard.*created surface.*400x240' 720 || fail=1
sleep 25; shot home
mon 'sendkey right'; changed right home
mon 'device_del kbd1'; sleep 4
wait_for 'usbkbd: keyboard unplugged\|usbkbd: keyboard stopped' 20 || fail=1
mon 'device_add usb-kbd,bus=usb-bus.1,port=2.1,id=kbd1'
end=$((SECONDS + 30))
until [ "$(grep -a -c 'usbkbd: keyboard on port' "$L")" -ge 2 ]; do
  [ $SECONDS -lt $end ] || { echo "keyboard not found again after replug"; fail=1; break; }
  sleep 1
done
sleep 2; mon 'sendkey right'; changed replug right
mon quit; wait $Q 2>/dev/null || true
grep -a 'usbkbd:\|usbroot:' "$L"
grep -a -q 'panic(cpu' "$L" && { echo "PANIC"; fail=1; }
cmp -s "$out/home.ppm" "$out/right.ppm" && { echo "screen unchanged after Right"; fail=1; }
cmp -s "$out/right.ppm" "$out/replug.ppm" && { echo "screen unchanged after Right on the replugged keyboard"; fail=1; }
[ $fail = 0 ] && echo "PASS" || { echo "FAIL"; exit 1; }
