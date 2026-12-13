#!/bin/bash
# Test the loader handoff with the patched 4 GB QEMU and a disposable RAM root.
set -euo pipefail
source "$(dirname "$0")/env.sh"
export RPX_GIC_SECURITY=1 RPX_RASPI4B_REV=0xc03114 QEMU_EXTRA="-m 4G"
cd "$XOP/loader"
for mode in smp single missing; do
  out="$RPX_ROOT/build/pi4-cpu-test/$mode"
  mkdir -p "$out"
  single=0; count=4; mask=f
  if [ "$mode" = single ]; then single=1; count=1; fi
  make BUILD_DIR="$out/obj" TEST_ENTROPY=1 PI4_SINGLE_CORE="$single" \
    ROOT_IMAGE="$RPX_ROOT/build/console-12m.hfs" ROOTDEV=md0 BOOTARGS="-v vnet=0" \
    IDENTITY="$RPX_ROOT/build/identity/identity.h" SWIFTC="$SWIFTC" LLD="$LLD" OBJCOPY="$OBJCOPY" \
    all > "$out/make.log" 2>&1 || { tail "$out/make.log"; exit 1; }
  image="$out/obj/loader.img"
  if [ "$mode" = missing ]; then
    # Park CPU 1 before it can clear its slot. Keep the shipping objects intact.
    mask=d; count=1
    sed '/^\.Lpi4_secondary:$/a\
    cmp x3, #1\
    b.eq .Lpark
' start.S > "$out/missing.S"
    clang --target=aarch64-none-elf -mcpu=cortex-a72 -DBCM2711=1 -c "$out/missing.S" -o "$out/missing.o"
    "$LLD" -T linker.ld --gc-sections --build-id=none -static "$out/missing.o" \
      "$out/obj"/{Loader,Entropy,BootArgs,Framebuffer,Identity,kernel_blob,root_blob}.o -o "$out/missing.elf"
    image="$out/missing.img"
    "$OBJCOPY" --output-target=binary "$out/missing.elf" "$image"
  fi
  QEMU_OUT="$out" "$RPX_ROOT/scripts/qemu-run.sh" 'startup PASS\|panic(cpu' 120 "$image"
  log="$out/serial.log"
  grep -F "loader CPU mask 0x000000000000000$mask," "$log"
  test "$(grep -c 'BCM2711CPU: registered CPU' "$log")" = "$count"
  grep -F 'init: startup PASS' "$log"
done
