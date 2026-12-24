#!/bin/bash
# Test the HDMI sound on QEMU, all the way: tvOS from the USB stick image, the Debug app's 440 Hz tone, tvOS's audio
# server with our plug-in (userland/audio), the kernel's driver (bsd/dev/arm/bcm_hdmi_audio.c) and its DMA, and what
# reaches the model of the HDMI block's FIFO (patches/qemu-pi4-audio.patch), read back by tools/hdmi-audio/check.py.
# The image needs scripts/install-gl.sh and scripts/install-apps.sh.
# With tools/cachecheck (does the DMA read what is in RAM, and not something only a cache has?):
#   SLOW=6 QEMU_EXTRA="-plugin tools/cachecheck/cachecheck.dylib,dma=1,log=build/cc-sound.log" scripts/test-sound.sh
# usage: test-sound.sh [IMAGE]    results: build/qemu-sound/{serial.log,hdmi.raw,hdmi.wav,tone.png}
set -euo pipefail
source "$(dirname "$0")/env.sh"
img=${1:-$RPX_ROOT/build/usb-only/pi4-tvos-usb.img}
out=$RPX_ROOT/build/qemu-sound
mkdir -p "$out"; rm -f "$out"/{serial.log,hdmi.*,*.ppm,*.png,m.sock}
[ -s "$img" ] || { echo "Missing disk image: $img" >&2; exit 1; }
mkfile -n 4k "$out/empty.img"
make -C "$XOP/loader" BUILD_DIR="$out/obj" PI4_SINGLE_CORE=0 TEST_ENTROPY=1 \
  ROOT_IMAGE="$out/empty.img" ROOTDEV=sd0 IDENTITY="$RPX_ROOT/build/identity/identity.h" \
  BOOTARGS="-v usbroot=2 vnet=0 launchd_unsecure_cache=1 slto_us=1000000 tlto_us=1000000 exec_env=DebugTV:DYLD_INSERT_LIBRARIES=/usr/local/lib/libtvpi.dylib;OS_ACTIVITY_DT_MODE=YES" \
  SWIFTC="$SWIFTC" LLD="$LLD" OBJCOPY="$OBJCOPY" all >"$out/make.log" 2>&1
export RPX_XHCI=1 RPX_GIC_SECURITY=1 RPX_RASPI4B_REV=0xc03114 RPX_HDMI_AUDIO=$out/hdmi.raw
M=$out/m.sock; L=$out/serial.log
"$QEMU" -M raspi4b -kernel "$out/obj/loader.img" -dtb "$XOP/loader/firmware/bcm2711-rpi-4-b.dtb" -m 4G \
  -display none -serial file:"$L" -monitor unix:"$M",server,nowait \
  -drive if=none,id=stick,format=raw,snapshot=on,file="$img" -device usb-storage,bus=usb-bus.1,port=1,drive=stick \
  -device usb-hub,bus=usb-bus.1,port=2,id=hub1 -device usb-kbd,bus=usb-bus.1,port=2.1,id=kbd1 \
  ${QEMU_EXTRA:-} < /dev/null > "$out/qemu.out" 2>&1 &
Q=$!
trap 'kill $Q 2>/dev/null || true' EXIT
mon() { printf '%s\n' "$1" | nc -U -w 1 "$M" >/dev/null 2>&1 || true; }
key() { mon "sendkey $1"; sleep $(($2 * ${SLOW:-1})); }
wait_for() { # pattern timeout_s
  local end=$((SECONDS + $2 * ${SLOW:-1}))
  until grep -a -q -- "$1" "$L" 2>/dev/null; do
    [ $SECONDS -lt $end ] && kill -0 $Q 2>/dev/null || { echo "timed out waiting for: $1"; return 1; }
    sleep 1
  done
}
fail=0
wait_for 'HeadBoard.*created surface.*400x240' 900 || fail=1
sleep $((25 * ${SLOW:-1}))
key ret 1; wait_for 'DebugTV: page' 60 || fail=1       # the first app of the Home screen
sleep $((8 * ${SLOW:-1}))
for _ in 1 2 3 4 5 6; do key down 2; done               # to its page Sound
key ret 10
mon "screendump $out/tone.ppm"; sleep 1; sips -s format png "$out/tone.ppm" --out "$out/tone.png" >/dev/null 2>&1 || true
mon quit; wait $Q 2>/dev/null || true
grep -a 'hdmi-audio:\|tvpi-audio:\|The counter stays' "$L" || true
grep -a -q 'panic(cpu' "$L" && { echo "PANIC"; fail=1; }
python3 "$RPX_ROOT/tools/hdmi-audio/check.py" "$out/hdmi.raw" --wav "$out/hdmi.wav" --tone 440 | tail -5
[ "${PIPESTATUS[0]}" = 0 ] || fail=1
[ $fail = 0 ] && echo "PASS" || { echo "FAIL"; exit 1; }
