#!/bin/bash
# Test video decoding on QEMU: tvOS from the USB stick image, and the Debug app's test films (userland/debug/make-clips.sh)
# through VideoToolbox, every frame compared with ffmpeg's. The image needs scripts/install-apps.sh.
# HEVC is decoded by the kernel's driver and userland/hevc, with tools/hevc's model of the hardware if build/hevc has it
# (RPX_HEVC_MODEL= : without; RPX_HEVC_BROKEN, RPX_HEVC_SMALL: tools/hevc/README.md), else by Apple's software.
# On the Mac's own cores (HVF) by default, which takes a minute or two; HVF=0: QEMU's translation, a Cortex-A72, slow.
# The frames a second say nothing about a Pi.
# Then the same films on the screen, with the player apps use: a picture of each. GL=software: the window server draws with
# OpenGL ES, as on the Pi, by Mesa's software driver (GL=0, the default: CoreAnimation's own software renderer).
# usage: test-video.sh [IMAGE]    env: BOOTARGS, SLOW (times longer), QEMU_EXTRA, OUT,
#   RPX_HVS_SCREEN=3840x2160: a TV of 4K, on which the 1080p interface is made larger by the display controller
#   CLIPS: the films that the image's Debug app has (build/clips); WANT: how many must be right (all)
#   results: build/qemu-video/{serial.log,video.png,film1.png...}
set -euo pipefail
source "$(dirname "$0")/env.sh"
img=${1:-$RPX_ROOT/build/usb-only/pi4-tvos-usb.img}
out=${OUT:-$RPX_ROOT/build/qemu-video}
clips=(${CLIPS:-$RPX_ROOT/build/clips}/*.mp4); WANT=${WANT:-${#clips[@]}}
mkdir -p "$out"; rm -f "$out"/{serial.log,m.sock,*.ppm,*.png,*.psnr}
[ -s "$img" ] || { echo "Missing disk image: $img" >&2; exit 1; }
who=DebugTV; gl=; [ "${GL:-0}" = 0 ] || { who=DebugTV,backboardd; gl=";TVPI_GL=$GL"; }
mkfile -n 4k "$out/empty.img"
make -C "$XOP/loader" BUILD_DIR="$out/obj" PI4_SINGLE_CORE=0 TEST_ENTROPY=1 \
  ROOT_IMAGE="$out/empty.img" ROOTDEV=sd0 IDENTITY="$RPX_ROOT/build/identity/identity.h" \
  BOOTARGS="-v usbroot=2 vnet=0 launchd_unsecure_cache=1 slto_us=1000000 tlto_us=1000000 exec_env=$who:DYLD_INSERT_LIBRARIES=/usr/local/lib/libtvpi.dylib;OS_ACTIVITY_DT_MODE=YES$gl ${BOOTARGS:-}" \
  SWIFTC="$SWIFTC" LLD="$LLD" OBJCOPY="$OBJCOPY" all >"$out/make.log" 2>&1
export RPX_XHCI=1 RPX_GIC_SECURITY=1 RPX_RASPI4B_REV=0xc03114
accel=; SLOW=${SLOW:-1}
[ "${HVF:-1}" = 0 ] || accel="-accel hvf -global cortex-a72-arm-cpu.has_el3=off -global cortex-a72-arm-cpu.has_el2=off"
M=$out/m.sock; L=$out/serial.log
"$QEMU" -M raspi4b $accel -kernel "$out/obj/loader.img" -dtb "$XOP/loader/firmware/bcm2711-rpi-4-b.dtb" -m 4G \
  -display none -serial file:"$L" -monitor unix:"$M",server,nowait \
  -drive if=none,id=stick,format=raw,snapshot=on,file="$img" -device usb-storage,bus=usb-bus.1,port=1,drive=stick \
  -device usb-hub,bus=usb-bus.1,port=2,id=hub1 -device usb-kbd,bus=usb-bus.1,port=2.1,id=kbd1 \
  ${QEMU_EXTRA:-} < /dev/null > "$out/qemu.out" 2>&1 &
Q=$!
trap 'kill $Q 2>/dev/null || true' EXIT
mon() { printf '%s\n' "$1" | nc -U -w 1 "$M" >/dev/null 2>&1 || true; }
key() { mon "sendkey $1"; sleep $(($2 * SLOW)); }
shot() { mon "screendump $out/$1.ppm"; sleep 0.5; sips -s format png "$out/$1.ppm" --out "$out/$1.png" >/dev/null 2>&1 || true; }
wait_for() { # pattern timeout_s
  local end=$((SECONDS + $2 * SLOW))
  until grep -a -q -- "$1" "$L" 2>/dev/null; do
    [ $SECONDS -lt $end ] && kill -0 $Q 2>/dev/null || { echo "timed out waiting for: $1"; return 1; }
    sleep 1
  done
}
fail=0
wait_for 'HeadBoard.*created surface.*400x240' 900 || fail=1
sleep $((25 * SLOW))
key ret 1; wait_for 'DebugTV: page' 60 || fail=1        # the first app of the Home screen
sleep $((5 * SLOW))
for _ in 1 2 3 4 5 6 7; do key down 1; done             # to its page Video & Web
wait_for 'DebugTV: page Video' 60 || fail=1
key ret 1
wait_for 'DebugTV: video: done' 1200 || fail=1
sleep 2; shot video
key down 2; key ret 0
films() { grep -a -c 'DebugTV: film: ' "$L" || true; }      # how many are over
if [ "$SLOW" = 1 ]; then
  for ((i = 1; i <= ${#clips[@]}; i++)); do
    until [ "$(films)" -ge $((i - 1)) ]; do kill -0 $Q 2>/dev/null || break; sleep 0.2; done
    sleep 2; shot film$i
  done
else    # a film begins some time after its turn does: pictures all the time, each the film's during which it was taken
  for ((k = 100; k < 999; k++)); do
    i=$(films); [ "$i" -lt ${#clips[@]} ] && kill -0 $Q 2>/dev/null || break
    sleep 1; shot now
    [ "$(films)" != "$i" ] || mv "$out/now.ppm" "$out/film$((i + 1))-$k.ppm"
  done
fi
wait_for 'DebugTV: film: done' 300 || fail=1
mon quit; wait $Q 2>/dev/null || true
grep -a -o 'DebugTV: \(video\|film\): .*' "$L" || true
grep -a -i 'tvpi-hevc\|hevc:' "$L" | tail -20 || true
grep -a -q 'panic(cpu' "$L" && { echo "PANIC"; fail=1; }
n=$(grep -a -c 'video: .*every frame right' "$L" || true)
[ "$n" -ge "$WANT" ] || fail=1
[ "$(grep -a -c 'film: .*: played' "$L" || true)" -ge "$WANT" ] || fail=1
grep -a 'BAD LIST' "$out/qemu.out" | sort | uniq -c | head && fail=1      # a display list the Pi's HVS would not show
# each picture of a film against ffmpeg's frames (without the top, where the film's name is): one of them must be the same but
# for the scaling and rounding. A wrong matrix, stride or plane is far below 30 dB, as is any other frame of these films.
compare() { # film's number, its name
  local clip=$2 list best=0 one how want w h picture
  for picture in "$out/film$1".ppm "$out/film$1"-???.ppm; do
    [ -s "$picture" ] || continue
    list=${picture%.ppm}.psnr how=bilinear want=30
    read -r w h <<< "$(sed -n 2p "$picture")"   # (the screen's size)
    [ "$w" -gt 1920 ] || case $2 in *2160p*) how=area want=23;; esac   # (the kernel may halve such a film, its colours to a quarter)
    ffmpeg -v error -i "$clip" -loop 1 -i "$picture" -filter_complex \
      "[0]scale=$w:$h:in_color_matrix=bt709:in_range=tv:flags=$how+full_chroma_int+full_chroma_inp+accurate_rnd,crop=$w:$((h*8/9)):0:$((h/9)),format=gbrp[a];[1]crop=$w:$((h*8/9)):0:$((h/9)),format=gbrp[b];[a][b]psnr=stats_file=$list:shortest=1" \
      -f null - </dev/null
    one=$(sed -n 's/.*psnr_avg:\([0-9.inf]*\) .*/\1/p' "$list" | sort -g | tail -1)
    best=$(printf '%s\n' "$best" "$one" | sort -g | tail -1)
  done
  echo "on the screen: $(basename "$2"): $best dB from ffmpeg's nearest frame"
  awk "BEGIN { exit !(\"$best\" == \"inf\" || $best >= ${want:-30}) }"
}
if command -v ffmpeg >/dev/null; then
  i=0; pids=()
  for f in "${clips[@]}"; do i=$((i + 1)); compare $i "$f" & pids+=($!); done
  for p in "${pids[@]}"; do wait "$p" || fail=1; done
fi
[ $fail = 0 ] && echo "PASS" || { echo "FAIL"; exit 1; }
