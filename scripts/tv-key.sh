#!/bin/bash
# Press keys on the running tvOS (QEMU raspi4b): they go in on the serial port, the kernel hands them to
# /dev/tvpi-keys, and libtvpi in backboardd sends them as HID keyboard events (docs/TVOS-BRINGUP.md, input).
# usage: tv-key.sh KEY...   KEY: up down left right select menu home play, or wait (half a second)
# Interactive instead: nc -U build/qemu/serial.sock, then arrows / Return / Esc / h / space.
set -euo pipefail
source "$(dirname "$0")/env.sh"
SOCK=${QEMU_OUT:-$RPX_ROOT/build/qemu}/serial.sock   # QEMU_OUT: as given to boot-tvos.sh
[ -S "$SOCK" ] || { echo "no $SOCK: is QEMU running (scripts/boot-tvos.sh)?"; exit 1; }
send() { printf "$1" | nc -U -w 1 "$SOCK" >/dev/null 2>&1 || true; sleep 0.4; }
for key in "$@"; do
  case $key in
    up) send '\033[A' ;; down) send '\033[B' ;; right) send '\033[C' ;; left) send '\033[D' ;;
    select|ok|enter) send '\r' ;; menu|back) send '\033' ;; home|tv) send 'h' ;; play|pause) send ' ' ;;
    wait) sleep 0.5 ;;
    *) echo "unknown key: $key"; exit 1 ;;
  esac
done
