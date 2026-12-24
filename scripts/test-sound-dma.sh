#!/bin/bash
# Does the sound's DMA read what is in RAM, or something only a cache has? QEMU has no caches, so tools/cachecheck
# looks. A small console root is enough: a program's bytes written to /dev/tvpi-audio start the driver
# (bsd/dev/arm/bcm_hdmi_audio.c) and its DMA. Two boots at once:
#   normal    nothing about the ring may be reported
#   control   wccached=1, the driver's uncached mapping counts as a cached one: the ring must be reported, or the
#             checker doesn't see this DMA at all
# usage: test-sound-dma.sh    results: build/qemu-sound-dma/{normal,control}/{serial.log,cc.log}
set -euo pipefail
source "$(dirname "$0")/env.sh"
out=$RPX_ROOT/build/qemu-sound-dma
mkdir -p "$out"
make -C "$XOP/loader" BUILD_DIR="$out/obj" TEST_ENTROPY=1 PI4_SINGLE_CORE=0 \
  ROOT_IMAGE="$RPX_ROOT/build/console-12m.hfs" ROOTDEV=md0 BOOTARGS="-v vnet=0" \
  IDENTITY="$RPX_ROOT/build/identity/identity.h" SWIFTC="$SWIFTC" LLD="$LLD" OBJCOPY="$OBJCOPY" all >"$out/make.log" 2>&1
export RPX_GIC_SECURITY=1 RPX_RASPI4B_REV=0xc03114

boot() { # name, more plugin arguments
  local d=$out/$1 q end
  mkdir -p "$d"; rm -f "$d"/{serial.log,cc.log,s.sock,m.sock,hdmi.raw}
  RPX_HDMI_AUDIO=$d/hdmi.raw "$QEMU" -M raspi4b -kernel "$out/obj/loader.img" -dtb "$XOP/loader/firmware/bcm2711-rpi-4-b.dtb" \
    -m 4G -display none -chardev "socket,id=s,path=$d/s.sock,server=on,wait=off,logfile=$d/serial.log" -serial chardev:s \
    -monitor "unix:$d/m.sock,server,nowait" \
    -plugin "$RPX_ROOT/tools/cachecheck/cachecheck.dylib,dma=1,max=100000,log=$d/cc.log$2" </dev/null >"$d/qemu.out" 2>&1 &
  q=$!
  until_log() { end=$((SECONDS + $2)); until grep -a -q -- "$1" "$d/serial.log" 2>/dev/null; do
    [ $SECONDS -lt $end ] && kill -0 $q 2>/dev/null || { echo "$d: timed out waiting for: $1"; return 1; }; sleep 0.5; done; }
  if until_log 'startup PASS' 400; then
    sleep 2
    { printf 'cat /bin/zsh > /dev/tvpi-audio\n'; sleep 3; } | nc -U "$d/s.sock" >/dev/null || true
    until_log 'hdmi-audio: on' 200 || true
    sleep 12                                    # several times round the ring
  fi
  printf 'quit\n' | nc -U -w 1 "$d/m.sock" >/dev/null 2>&1 || true
  wait $q 2>/dev/null || true
}
boot normal "" & boot control ",wccached=1" & wait

python3 - "$out" <<'P'
import os, re, sys
fail = 0
for name in "normal", "control":
    d = os.path.join(sys.argv[1], name)
    serial = open(d + "/serial.log", errors="replace").read()
    at = re.search(r"ring at (0x[0-9a-f]+)", serial)
    if not at or "hdmi-audio: on" not in serial:
        print(f"{name}: the sound did not start"); fail = 1; continue
    lo = int(at[1], 16) & 0x3fffffff
    hi = lo + 256 * 192 * 8 + 192 * 8 + 512 * 32        # struct ha_memory
    log = open(d + "/cc.log", errors="replace").read()
    ring = [l for l in log.splitlines() if (p := re.search(r" pa=([0-9a-f]+)", l)) and lo <= int(p[1], 16) < hi]
    kinds = {}
    for l in ring:
        kinds[l.split()[0]] = kinds.get(l.split()[0], 0) + 1
    reads = int(re.search(r"devices: (\d+) reads", log)[1])
    raw = open(d + "/hdmi.raw", "rb").read() if os.path.exists(d + "/hdmi.raw") else b""
    print(f"{name}: ring at {lo:#x}; {reads} reads by devices, {len(raw)} bytes at the FIFO; reported in the ring: {kinds or 'nothing'}")
    if reads < 192 * 2 * 256:
        print("  too few reads: the checker does not see the DMA"); fail = 1
    if name == "normal" and ring or name == "control" and "DEV_READ" not in kinds:
        print("  wrong"); print("\n".join(ring[:5])); fail = 1
print("FAIL" if fail else "PASS")
sys.exit(fail)
P
