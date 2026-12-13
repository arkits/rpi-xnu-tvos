#!/bin/bash
# Boot a Pi 4 loader image in QEMU under the cache checker.
# usage: tools/cachecheck/run.sh <loader.img> <outdir>   (needs startup PASS or panic on serial)
# CC_UNTIL=<grep pattern>: stop at that instead; QEMU_EXTRA: more QEMU arguments; CC_ARGS: more plugin arguments
# (e.g. CC_ARGS=,genet=0xfd580000 RPX_GENET=1 QEMU_EXTRA="-nic user" for the Ethernet driver's DMA buffers).
set -u
cd "$(dirname "$0")/../.."
IMG=$1; OUT=$2; mkdir -p "$OUT"; rm -f "$OUT/cc.log" "$OUT/serial.log"
RPX_RASPI4B_REV=0xc03114 RPX_GIC_SECURITY=1 deps/qemu-src/build/qemu-system-aarch64 -M raspi4b -m 4G \
  -kernel "$IMG" -dtb deps/pi-firmware/bcm2711-rpi-4-b.dtb -display none -serial file:"$OUT/serial.log" \
  -monitor none ${QEMU_EXTRA:-} -plugin tools/cachecheck/cachecheck.dylib,log="$OUT/cc.log",nc=0xd8+0x20${CC_ARGS:-} 2>/dev/null & P=$!
for i in $(seq 1 400); do grep -q "${CC_UNTIL:-startup PASS\|panic}" "$OUT/serial.log" 2>/dev/null && break; sleep 1; done
sleep 3; kill $P; wait $P 2>/dev/null
echo "boot: $(grep -o 'startup PASS\|panic.*' "$OUT/serial.log" | head -1) after ${i}s; CPUs: $(grep -c 'registered CPU' "$OUT/serial.log")"
tail -1 "$OUT/cc.log"
