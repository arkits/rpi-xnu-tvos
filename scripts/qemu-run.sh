#!/bin/bash
# Boot loader.img on QEMU raspi4b headless; wait for a serial marker; screendump; quit.
# usage: qemu-run.sh [marker] [timeout_s] [image]   -> build/qemu/{serial.log,screen.png}
# The serial port is also the socket build/qemu/serial.sock: type into it (scripts/tv-key.sh, or nc -U) while it runs.
set -u
source "$(dirname "$0")/env.sh"
MARK=${1:-"darwin#"}; TMO=${2:-240}; IMG=${3:-$XOP/loader/build/loader.img}
O=${QEMU_OUT:-$RPX_ROOT/build/qemu}; mkdir -p "$O"; rm -f "$O"/{serial.log,screen.*,m.sock,serial.sock}
SOCK=$O/m.sock
$QEMU -M raspi4b -kernel "$IMG" -dtb "$XOP/loader/firmware/bcm2711-rpi-4-b.dtb" \
  -display ${QEMU_DISPLAY:-none} -chardev socket,id=ser0,path="$O/serial.sock",server=on,wait=off,logfile="$O/serial.log" \
  -serial chardev:ser0 -monitor unix:"$SOCK",server,nowait ${QEMU_EXTRA:-} \
  < /dev/null > "$O/qemu.out" 2>&1 &
QPID=$!
end=$((SECONDS+TMO)); found=0
while [ $SECONDS -lt $end ] && kill -0 $QPID 2>/dev/null; do
  grep -q -- "$MARK" "$O/serial.log" 2>/dev/null && { found=1; break; }
  sleep 1
done
sleep ${SETTLE:-2}
# only while our QEMU lives: once it has gone, the socket may already be the next QEMU's (same QEMU_OUT)
if kill -0 $QPID 2>/dev/null; then
  printf 'screendump %s/screen.ppm\n' "$O" | nc -U -w 3 "$SOCK" >/dev/null 2>&1; sleep 1
  printf 'quit\n' | nc -U -w 2 "$SOCK" >/dev/null 2>&1
fi
wait $QPID 2>/dev/null
[ -f "$O/screen.ppm" ] && sips -s format png "$O/screen.ppm" --out "$O/screen.png" >/dev/null 2>&1
echo "marker found: $found  serial lines: $(wc -l < "$O/serial.log")  screen: $(ls "$O"/screen.png 2>/dev/null)"
