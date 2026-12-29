#!/bin/bash
# Test the window server on OpenGL ES in QEMU: tvOS from the USB stick image with backboardd's CoreAnimation drawing
# through userland/eagl and Mesa (docs/TVOS-BRINGUP.md, 25). The image must have the pieces: scripts/install-gl.sh.
#   WSGL=software   (default) Mesa's software driver draws: the Home screen must come up as it does without.
#   WSGL=1          Mesa's v3d driver on the kernel's: QEMU's V3D model draws nothing, so the screen stays empty;
#                   what this shows is that the jobs of a real frame get through the kernel driver.
#   WSGL=0          as it was: CoreAnimation's software renderer (for a picture to compare with).
#   WSGL=force      v3d without the look at what it draws first (which QEMU's model fails).
#   WSGL_MOVES=N    then N more moves, a key every WSGL_MOVE_S (0.5) seconds: frame rates while moving.
#   WSGL_KEYS="..." then these keys (QEMU's names), one every WSGL_KEY_S (20) seconds.
#   WSGL_NET=1      the Pi's Ethernet (QEMU's GENET model) on QEMU's user network, so tvOS reaches the internet.
#   WSGL_QEMU="..." more arguments for QEMU (tools/glcost: -plugin ...).
#   HVF=1           on the Mac's own cores: a run takes a minute or two, and moves come as fast as on the Pi.
#   WSGL_SWITCH=1   then the key G on the serial console: backboardd again, without OpenGL ES (switched.png).
# Results: build/qemu-wsgl/{serial.log,home.png,later.png}
set -euo pipefail
source "$(dirname "$0")/env.sh"
img=${1:-$RPX_ROOT/build/usb-only/pi4-tvos-usb.img}
how=${WSGL:-software}
out=${WSGL_OUT:-$RPX_ROOT/build/qemu-wsgl}      # WSGL_OUT: another place, for runs side by side
mkdir -p "$out"; rm -f "$out"/serial.log "$out"/*.ppm "$out"/*.png "$out"/m.sock "$out"/serial.sock
[ -s "$img" ] || { echo "Missing disk image: $img" >&2; exit 1; }
mkfile -n 4k "$out/empty.img"
make -C "$XOP/loader" BUILD_DIR="$out/obj" PI4_SINGLE_CORE=0 TEST_ENTROPY=1 \
  ROOT_IMAGE="$out/empty.img" ROOTDEV=sd0 IDENTITY="$RPX_ROOT/build/identity/identity.h" \
  BOOTARGS="-v usbroot=2 vnet=0 launchd_unsecure_cache=1 slto_us=1000000 tlto_us=1000000 ml-timeout-lock-panic-scale=20 v3d_wait=${V3D_WAIT:-5} exec_env=backboardd:TVPI_GL=$how ${WSGL_ARGS:-}" \
  SWIFTC="$SWIFTC" LLD="$LLD" OBJCOPY="$OBJCOPY" all >"$out/make.log" 2>&1
export RPX_XHCI=1 RPX_GIC_SECURITY=1 RPX_RASPI4B_REV=0xc03114
net=()
if [ -n "${WSGL_NET:-}" ]; then export RPX_GENET=1; net=(-nic user); fi
M=$out/m.sock; L=$out/serial.log
accel=; [ "${HVF:-0}" = 0 ] || accel="-accel hvf -global cortex-a72-arm-cpu.has_el3=off -global cortex-a72-arm-cpu.has_el2=off"
"$QEMU" -M raspi4b $accel -kernel "$out/obj/loader.img" -dtb "$XOP/loader/firmware/bcm2711-rpi-4-b.dtb" -m 4G \
  -display none -chardev socket,id=ser0,path="$out/serial.sock",server=on,wait=off,logfile="$L" \
  -serial chardev:ser0 -monitor unix:"$M",server,nowait \
  -drive if=none,id=stick,format=raw,snapshot=on,file="$img" -device usb-storage,bus=usb-bus.1,port=1,drive=stick \
  -device usb-hub,bus=usb-bus.1,port=2,id=hub1 -device usb-kbd,bus=usb-bus.1,port=2.1,id=kbd1 \
  ${net[@]+"${net[@]}"} ${WSGL_QEMU:-} < /dev/null > "$out/qemu.out" 2>&1 &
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
fail=0
wait_for 'HeadBoard.*created surface.*400x240' ${TIMEOUT:-1200} || fail=1
sleep ${SETTLE:-60}; shot home
mon 'sendkey right'; sleep ${SETTLE:-60}; shot later
# WSGL_MOVES=N: then N more moves, Right and Left by turns, one every WSGL_MOVE_S seconds (frame rates while moving)
for ((i = 0; i < ${WSGL_MOVES:-0}; i++)); do
  [ $((i % 2)) = 0 ] && mon 'sendkey left' || mon 'sendkey right'
  sleep ${WSGL_MOVE_S:-0.5}
done
# WSGL_KEYS="home down ret": then these keys, one every WSGL_KEY_S (20) seconds, and a picture (keys.png)
for k in ${WSGL_KEYS:-}; do mon "sendkey $k"; sleep "${WSGL_KEY_S:-20}"; done
[ -z "${WSGL_KEYS:-}" ] || shot keys
if [ -n "${WSGL_SWITCH:-}" ]; then
  # the key G on the serial console: backboardd starts again without OpenGL ES (libtvpi), and the Home screen comes back
  # (the kernel stops telling of each new surface after the first ones: the ports HeadBoard makes for its pictures are counted)
  again='HeadBoard.*port for surface.*(400x240)'
  before=$(grep -a -c "$again" "$L")
  printf 'G' | nc -U -w 1 "$out/serial.sock" >/dev/null 2>&1 || true
  wait_for 'libtvpi: a key asks for the window server without OpenGL ES' 60 || fail=1
  end=$((SECONDS + ${TIMEOUT:-1200}))
  until [ "$(grep -a -c "$again" "$L")" -gt "$before" ]; do
    [ $SECONDS -lt $end ] && kill -0 $Q 2>/dev/null || { echo "the Home screen did not come back after the key G"; fail=1; break; }
    sleep 2
  done
  sleep ${SETTLE:-60}; shot switched
  [ "$(grep -a -c "tvpi-gl: the window server's renderer" "$L")" = 1 ] || { echo "OpenGL ES again after the key G"; fail=1; }
fi
mon quit; wait $Q 2>/dev/null || true
grep -a 'tvpi-gl:\|hakios-gl:\|libtvpi: .*\(gl\|GL\|copy_iosurface\)' "$L" | cut -c1-240 | head -${LINES_SHOWN:-80} || true
grep -a -q 'panic(cpu' "$L" && { echo "PANIC"; grep -a -A12 'panic(cpu' "$L" | head -30; fail=1; }
echo "backboardd started $(grep -a -c 'exec: backboardd gets DYLD_INSERT' "$L") time(s)"
if [ "$how" != 0 ]; then
  grep -a -q "tvpi-gl: the window server's renderer: CA::OGL::GLESContext 0x" "$L" || { echo "the window server did not get an OpenGL ES renderer"; fail=1; }
fi
cmp -s "$out/home.ppm" "$out/later.ppm" && echo "(the screen did not change after Right)"
[ $fail = 0 ] && echo "PASS (look at $out/home.png)" || { echo "FAIL"; exit 1; }
