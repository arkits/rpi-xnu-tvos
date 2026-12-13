#!/bin/bash
# Press keys on the running tvOS (QEMU raspi4b, or a real Pi on a USB serial adapter): they go in on the serial port, the kernel hands them to
# /dev/tvpi-keys, and libtvpi in backboardd sends them as HID keyboard events (docs/TVOS-BRINGUP.md, input).
# usage: tv-key.sh KEY...   KEY: up down left right select menu home play, or wait (half a second)
# Interactive instead: nc -U build/qemu/serial.sock, then arrows / Return / Esc / h / space.
# Real Pi: used when no QEMU socket exists, or with PI_SERIAL=/dev/cu.usbserial-XXXX (115200 8N1; Pi pin 10 = RX).
set -euo pipefail
source "$(dirname "$0")/env.sh"
SOCK=${QEMU_OUT:-$RPX_ROOT/build/qemu}/serial.sock   # QEMU_OUT: as given to boot-tvos.sh
DEV=${PI_SERIAL:-}
if [ -z "$DEV" ] && [ ! -S "$SOCK" ]; then DEV=$(ls /dev/cu.usbserial-* 2>/dev/null | head -1 || true); fi
if [ -n "$DEV" ]; then
  stty -f "$DEV" 115200 cs8 -cstopb -parenb clocal raw 2>/dev/null || true
  send() { printf "$1" > "$DEV"; sleep 0.4; }
elif [ -S "$SOCK" ]; then
  send() { printf "$1" | nc -U -w 1 "$SOCK" >/dev/null 2>&1 || true; sleep 0.4; }
else
  echo "no $SOCK and no /dev/cu.usbserial-*: is QEMU running, or the Pi's serial adapter plugged in?"; exit 1
fi
for key in "$@"; do
  case $key in
    up) send '\033[A' ;; down) send '\033[B' ;; right) send '\033[C' ;; left) send '\033[D' ;;
    select|ok|enter) send '\r' ;; menu|back) send '\033' ;; home|tv) send 'h' ;; play|pause) send ' ' ;;
    wait) sleep 0.5 ;;
    *) echo "unknown key: $key"; exit 1 ;;
  esac
done
