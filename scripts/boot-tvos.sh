#!/bin/bash
# Boot the tvOS SD image (build/sd/tvos.img) on QEMU raspi4b; serial log and a screenshot in build/qemu/.
# usage: boot-tvos.sh [marker] [timeout_s]      env: BOOTARGS (extra), NOLOADER=1 (reuse loader.img),
#   TVOS_IMG (another SD image), QEMU_OUT (another output directory: to run a second QEMU beside the first),
#   NET=1 (a virtio-net card on QEMU user networking: most Home screen apps won't open offline)
set -euo pipefail
source "$(dirname "$0")/env.sh"
IMG=${TVOS_IMG:-$RPX_ROOT/build/sd/tvos.img}
# never let two writers at the same HFS volume: another QEMU, or macOS
if pgrep -f "qemu-system-aarch64.*$IMG" >/dev/null; then echo "a QEMU is already running on $IMG"; exit 1; fi
attached() { [[ "$(hdiutil info)" == *"$IMG"* ]]; }
# (build/sd/root and disk.dev belong to tvos.img: only for that image are they taken down here)
if [ "$IMG" = "$RPX_ROOT/build/sd/tvos.img" ]; then
  if [[ "$(mount)" == *"$RPX_ROOT/build/sd/root"* ]]; then diskutil unmount "$RPX_ROOT/build/sd/root" >/dev/null; fi
  for i in 1 2 3 4 5; do attached || break; hdiutil detach "$(cat "$RPX_ROOT/build/sd/disk.dev")" >/dev/null 2>&1 || sleep 2; done
fi
if attached; then echo "tvos.img is still attached to macOS"; exit 1; fi
# slto_us/tlto_us: spinlock timeouts of 1 s, not 55 ms -- QEMU's virtual CPUs are host threads, and one the host
# deschedules looks like a stuck lock owner to the others ("Ticket spinlock ... timeout", docs/TVOS-BRINGUP.md)
if [ -z "${NOLOADER:-}" ]; then
  [ -f "$RPX_ROOT/build/sd/empty-root.img" ] || mkfile -n 4k "$RPX_ROOT/build/sd/empty-root.img"
  make -C "$XOP/loader" TEST_ENTROPY=1 ROOT_IMAGE="$RPX_ROOT/build/sd/empty-root.img" ROOTDEV=sd0 IDENTITY="$RPX_ROOT/build/identity/identity.h" \
    BOOTARGS="launchd_unsecure_cache=1 slto_us=1000000 tlto_us=1000000 ${BOOTARGS:-}" SWIFTC="$SWIFTC" LLD="$LLD" OBJCOPY="$OBJCOPY" all \
    > "$RPX_ROOT/build-loader.log" 2>&1 || { tail -5 "$RPX_ROOT/build-loader.log"; exit 1; }
fi
# HVF=1: the guest's processors run on the Mac's own cores (Hypervisor.framework) instead of QEMU's instruction
# translation. HVF refuses a processor with EL3 or EL2, so the Cortex-A72s of raspi4b go without them.
[ "${HVF:-0}" = 1 ] && QEMU_EXTRA="-accel hvf -global cortex-a72-arm-cpu.has_el3=off -global cortex-a72-arm-cpu.has_el2=off ${QEMU_EXTRA:-}"
# NET=1: en0 (docs/TVOS-BRINGUP.md section 19). TV, Arcade, Music, App Store... refuse to open without the Internet.
[ "${NET:-0}" = 1 ] && QEMU_EXTRA="-netdev user,id=n0 -device virtio-net-device,netdev=n0 ${QEMU_EXTRA:-}"
QEMU_EXTRA="-drive if=sd,format=raw,file=$IMG ${QEMU_EXTRA:-}" "$RPX_ROOT/scripts/qemu-run.sh" "${1:-NEVER-MATCH}" "${2:-600}"
