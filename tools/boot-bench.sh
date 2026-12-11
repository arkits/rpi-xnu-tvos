#!/bin/bash
# Boot tvOS N times; for each: seconds from QEMU start to HeadBoard drawing (the Home screen), or a hang.
# usage: tools/boot-bench.sh [N]
cd "$(dirname "$0")/.." || exit 1
for i in $(seq 1 "${1:-2}"); do
  scripts/boot-tvos.sh NEVER-MATCH 600 > build/qemu/boot.out 2>&1 &
  until pgrep -f 'qemu-system-aarch64 -M' >/dev/null; do sleep 0.5; done
  t0=$(date +%s); home=""
  while pgrep -f 'qemu-system-aarch64 -M' >/dev/null; do
    if grep -a -q 'MiniIOSurface: opened by HeadBoard' build/qemu/serial.log 2>/dev/null; then home=$(( $(date +%s) - t0 )); break; fi
    if [ $(( $(date +%s) - t0 )) -gt 120 ] && [ "$(wc -l < build/qemu/serial.log)" -lt 120 ]; then break; fi
    sleep 1
  done
  if [ -n "$home" ]; then echo "boot $i: Home screen app up at ${home}s"
  else echo "boot $i: HUNG or no Home screen (serial $(wc -l < build/qemu/serial.log) lines)"; fi
  printf 'quit\n' | nc -U -w 2 build/qemu/m.sock >/dev/null 2>&1; wait
done
