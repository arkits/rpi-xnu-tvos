#!/bin/bash
# Test the YouTube app in tvOS on QEMU (the Mac's own cores, two minutes or so; HVF=0: translated, slow). tvOS's WebKit has no
# Media Source; the app adds it (userland/youtube/mse.m), and userland/youtube/tests/player.html tries it.
# The image is copied (its blocks shared); in the copy TubeTV is the only app of ours, so the Home screen's first.
# usage: test-youtube.sh [IMAGE]   env: LEAVE=1: a film plays while the app is left and opened again; URL=https://... another page, then only pictures: KEYS="ret down ..." (QEMU's names), one
#   every KEY_S (5) seconds, a picture after each; APP_ENV=";NAME=VALUE..." for the app; GL=software, SLOW, QEMU_EXTRA, OUT, BOOTARGS
#   results: build/qemu-youtube/{serial.log,*.png}
set -euo pipefail
source "$(dirname "$0")/env.sh"
img=${1:-$RPX_ROOT/build/usb-only/pi4-tvos-usb.img}
out=${OUT:-$RPX_ROOT/build/qemu-youtube}; T=$RPX_ROOT/userland/youtube
mkdir -p "$out"; rm -f "$out"/{serial.log,m.sock,*.ppm,*.png,stick-*.img}
stick=$out/stick-$$.img; cp -c "$img" "$stick"
export RPX_XHCI=1 RPX_GIC_SECURITY=1 RPX_RASPI4B_REV=0xc03114 RPX_GENET=1
Q=; server=
trap 'kill $Q $server 2>/dev/null || true; rm -f "$stick"' EXIT
"$T/tests/make-clips.sh" "$out/clips"; cp "$T/tests/player.html" "$out/clips/"
PORT=$((20000 + RANDOM % 20000))
python3 -m http.server $PORT --bind 127.0.0.1 --directory "$out/clips" >/dev/null 2>&1 & server=$!; disown
url=${URL:-http://10.0.2.2:$PORT/player.html${LEAVE:+#leave}}
# (the app with pages without TLS allowed is only this copy's: the usual one is built again after)
TUBE_HTTP=1 TVOS_APPS=youtube "$(dirname "$0")/install-apps.sh" "$stick" >"$out/install.log" 2>&1 || { cat "$out/install.log"; exit 1; }
"$T/build.sh" "$RPX_ROOT/build/userland/TubeTV.app" >/dev/null
who=TubeTV; gl=; [ "${GL:-0}" = 0 ] || { who=TubeTV,backboardd; gl=";TVPI_GL=$GL"; }
mkfile -n 4k "$out/empty.img"
make -C "$XOP/loader" BUILD_DIR="$out/obj" PI4_SINGLE_CORE=0 TEST_ENTROPY=1 \
  ROOT_IMAGE="$out/empty.img" ROOTDEV=sd0 IDENTITY="$RPX_ROOT/build/identity/identity.h" \
  BOOTARGS="-v usbroot=2 vnet=0 launchd_unsecure_cache=1 slto_us=1000000 tlto_us=1000000 exec_env=$who:DYLD_INSERT_LIBRARIES=/usr/local/lib/libtvpi.dylib;OS_ACTIVITY_DT_MODE=YES;TUBE_URL=$url${APP_ENV:-}$gl ${BOOTARGS:-}" \
  SWIFTC="$SWIFTC" LLD="$LLD" OBJCOPY="$OBJCOPY" all >"$out/make.log" 2>&1
accel=; SLOW=${SLOW:-1}
[ "${HVF:-1}" = 0 ] || accel="-accel hvf -global cortex-a72-arm-cpu.has_el3=off -global cortex-a72-arm-cpu.has_el2=off"
M=$out/m.sock; L=$out/serial.log
"$QEMU" -M raspi4b $accel -kernel "$out/obj/loader.img" -dtb "$XOP/loader/firmware/bcm2711-rpi-4-b.dtb" -m 4G \
  -display none -serial file:"$L" -monitor unix:"$M",server,nowait \
  -drive if=none,id=stick,format=raw,snapshot=on,file="$stick" -device usb-storage,bus=usb-bus.1,port=1,drive=stick \
  -device usb-hub,bus=usb-bus.1,port=2,id=hub1 -device usb-kbd,bus=usb-bus.1,port=2.1,id=kbd1 \
  -nic user ${QEMU_EXTRA:-} < /dev/null > "$out/qemu.out" 2>&1 &
Q=$!
mon() { printf '%s\n' "$1" | nc -U -w 1 "$M" >/dev/null 2>&1 || true; }
shot() { mon "screendump $out/$1.ppm"; sleep 0.5; sips -s format png "$out/$1.ppm" --out "$out/$1.png" >/dev/null 2>&1 || true; rm -f "$out/$1.ppm"; }
wait_for() { # pattern timeout_s
  local end=$((SECONDS + $2 * SLOW))
  until grep -a -q -- "$1" "$L" 2>/dev/null; do
    [ $SECONDS -lt $end ] && kill -0 $Q 2>/dev/null || { echo "timed out waiting for: $1"; return 1; }
    sleep 0.5
  done
}
fail=0
wait_for 'HeadBoard.*created surface.*400x240' 900 || fail=1
sleep $((25 * SLOW)); shot home
mon 'sendkey ret'
wait_for 'TubeTV: loaded' 120 || fail=1
if [ -n "${LEAVE:-}" ]; then
  wait_for 'TubeTV: PLAYING' 60 || fail=1; shot plays
  mon 'sendkey home'; sleep $((8 * SLOW)); shot left
  mon 'sendkey ret'
  wait_for 'TubeTV: RESULT' 90 || fail=1; shot again
  grep -a -q 'TubeTV: RESULT PASS' "$L" || fail=1
elif [ -z "${URL:-}" ]; then
  wait_for 'TubeTV: READY\|TubeTV: RESULT' 120 || fail=1; shot player
  wait_for 'TubeTV: RESULT' 60 || fail=1
  grep -a -q 'TubeTV: RESULT PASS' "$L" || fail=1
else
  sleep $((15 * SLOW)); shot page; i=0
  for k in ${KEYS:-}; do i=$((i + 1)); mon "sendkey $k"; sleep $((${KEY_S:-5} * SLOW)); shot "key$i-$k"; done
  sleep $((${STAY:-0} * SLOW)); shot last
fi
mon quit; wait $Q 2>/dev/null || true
grep -a -o 'TubeTV: .*' "$L" | cut -c1-300 || true
grep -a -q 'panic(cpu' "$L" && { echo "PANIC"; fail=1; }
grep -a 'BAD LIST' "$out/qemu.out" | sort | uniq -c | head && fail=1
[ $fail = 0 ] && echo "PASS" || { echo "FAIL"; exit 1; }
