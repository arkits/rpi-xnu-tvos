#!/bin/bash
# Test OpenGL ES on QEMU: Mesa and its test program (userland/mesa/gltest, started by libtvpi after boot) on top of
# the kernel's V3D driver and the V3D model of patches/qemu-pi4-v3d.patch.
#   GL_SOFTWARE=1   Mesa's software driver draws: every pixel the test looks at must be right (the run must PASS).
#   default         Mesa's v3d driver gives the kernel its buffers and jobs. The model ends the jobs and draws
#                   nothing, so the pixels are wrong and the test says FAIL; the run is good if the test got to its
#                   end with the V3D as its driver, and the kernel had no job stop and did not panic.
#                   Only a Pi says whether the V3D draws what Mesa asks for.
# The image must have the pieces in it: scripts/build-mesa.sh, then scripts/install-gl.sh IMAGE.
#   SNAPSHOT=off    the run writes to the image (two runs: the second finds the first one's shader cache).
# Results: build/qemu-gl/serial.log
set -euo pipefail
source "$(dirname "$0")/env.sh"
img=${1:-$RPX_ROOT/build/usb-only/pi4-tvos-usb.img}
out=$RPX_ROOT/build/qemu-gl
mkdir -p "$out"; rm -f "$out"/{serial.log,m.sock,serial.sock}
[ -s "$img" ] || { echo "Missing disk image: $img" >&2; exit 1; }
software=${GL_SOFTWARE:-0}
env=; [ "$software" = 1 ] && env="exec_env=configd:TVPI_GL_SOFTWARE=1"
mkfile -n 4k "$out/empty.img"
make -C "$XOP/loader" BUILD_DIR="$out/obj" PI4_SINGLE_CORE=0 TEST_ENTROPY=1 \
  ROOT_IMAGE="$out/empty.img" ROOTDEV=sd0 IDENTITY="$RPX_ROOT/build/identity/identity.h" \
  BOOTARGS="-v usbroot=2 vnet=0 launchd_unsecure_cache=1 slto_us=1000000 tlto_us=1000000 v3d_wait=${V3D_WAIT:-5} gltest=1 $env ${V3D_ARGS:-}" \
  SWIFTC="$SWIFTC" LLD="$LLD" OBJCOPY="$OBJCOPY" all >"$out/make.log" 2>&1
export RPX_XHCI=1 RPX_GIC_SECURITY=1 RPX_RASPI4B_REV=0xc03114
M=$out/m.sock; L=$out/serial.log
"$QEMU" -M raspi4b -kernel "$out/obj/loader.img" -dtb "$XOP/loader/firmware/bcm2711-rpi-4-b.dtb" -m 4G \
  -display none -chardev socket,id=ser0,path="$out/serial.sock",server=on,wait=off,logfile="$L" \
  -serial chardev:ser0 -monitor unix:"$M",server,nowait \
  -drive if=none,id=stick,format=raw,snapshot=${SNAPSHOT:-on},file="$img" -device usb-storage,bus=usb-bus.1,port=1,drive=stick \
  < /dev/null > "$out/qemu.out" 2>&1 &
Q=$!
trap 'kill $Q 2>/dev/null || true' EXIT
end=$((SECONDS + ${TIMEOUT:-1500}))
until grep -a -q 'gltest: PASS\|gltest: FAIL\|panic(cpu' "$L" 2>/dev/null; do
  [ $SECONDS -lt $end ] && kill -0 $Q 2>/dev/null || { echo "timed out waiting for the gltest: lines"; break; }
  sleep 2
done
sleep 12        # (for the kernel's line about the jobs it ran, every ten seconds)
printf 'quit\n' | nc -U -w 2 "$M" >/dev/null 2>&1 || true
wait $Q 2>/dev/null || true
grep -a 'gltest:\|tvpi-gltest\|v3d: [0-9]* s:\|v3d: .*resetting\|v3d: MMU: \|v3d: PASS\|v3d: FAIL\|v3d: no buffer' "$L" || true
grep -a 'bcm2711_v3d' "$out/qemu.out" | head -20 || true
grep -a -q 'panic(cpu' "$L" && { echo "PANIC"; grep -a -A12 'panic(cpu' "$L" | head -30; echo FAIL; exit 1; }
if [ "$software" = 1 ]; then
  grep -a -q 'gltest: PASS' "$L" && echo "PASS (software driver: the pixels are right)" || { echo "FAIL"; exit 1; }
else
  grep -a -q 'gltest: \(PASS\|FAIL\).*drawn by the V3D' "$L" || { echo "FAIL: the test did not get to its end on the V3D"; exit 1; }
  grep -a -q 'v3d: .*resetting\|v3d: MMU: ' "$L" && { echo "FAIL: a job stopped, or the MMU complained"; exit 1; }
  echo "PASS (v3d driver: the test ran to its end; the model draws nothing, so the pixels are not looked at)"
fi
