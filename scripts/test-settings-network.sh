#!/bin/bash
# Test that tvOS knows the Pi 4's Ethernet: tvOS from the USB stick image in QEMU, with QEMU's GENET model on user
# networking (RPX_GENET=1), then Settings > Network on the screen (docs/TVOS-BRINGUP.md, 26: "What Settings reads").
# The image needs the libtvpi that leaves en0 to configd when en0 is in IOKit (scripts/install-gl.sh puts it there).
# The image is used with snapshot=on: nothing is written to it.
# Checks on the serial log and the packet capture:
#   - en0 in the registry (MiniIONetworkStack);
#   - the kernel's DHCP client handing over to IPConfiguration, and IPConfiguration's own DHCP exchange;
#   - DNS answered and TCP connections to the outside opened after the handover (internet traffic).
# The screenshot (settings-network.png) must show Ethernet, 10.0.2.15, 255.255.255.0, 10.0.2.2, 10.0.2.3 and
# 52:54:00:12:34:56: look at it.
# Keys (QEMU's USB keyboard): from the Home screen Down x2 and Right x6 to Settings (the last on the last row, the
# second or third; more Downs and Rights than apps stop there), Return; Down x9 to Network (General, Profiles and Accounts,
# Video and Audio, Screen Saver, Notifications, AirPlay and Apple Home, Remotes and Devices, Accessibility, Apps), Return.
# HVF=1: on the Mac's own cores, two minutes instead of twenty.
# Results: build/qemu-settings-net/{serial.log,eth.pcap,home.png,settings.png,settings-network.png}
set -euo pipefail
source "$(dirname "$0")/env.sh"
img=${1:-$RPX_ROOT/build/usb-only/pi4-tvos-usb.img}
out=$RPX_ROOT/build/qemu-settings-net
mkdir -p "$out"; rm -f "$out"/serial.log "$out"/*.ppm "$out"/*.png "$out"/m.sock "$out"/serial.sock "$out"/eth.pcap
[ -s "$img" ] || { echo "Missing disk image: $img" >&2; exit 1; }
mkfile -n 4k "$out/empty.img"
make -C "$XOP/loader" BUILD_DIR="$out/obj" PI4_SINGLE_CORE=0 TEST_ENTROPY=1 \
  ROOT_IMAGE="$out/empty.img" ROOTDEV=sd0 IDENTITY="$RPX_ROOT/build/identity/identity.h" \
  BOOTARGS="-v usbroot=2 vnet=0 launchd_unsecure_cache=1 slto_us=1000000 tlto_us=1000000 ${NET_ARGS:-}" \
  SWIFTC="$SWIFTC" LLD="$LLD" OBJCOPY="$OBJCOPY" all >"$out/make.log" 2>&1
export RPX_GENET=1 RPX_XHCI=1 RPX_GIC_SECURITY=1 RPX_RASPI4B_REV=0xc03114
accel=
[ "${HVF:-0}" = 0 ] || accel="-accel hvf -global cortex-a72-arm-cpu.has_el3=off -global cortex-a72-arm-cpu.has_el2=off"
M=$out/m.sock; L=$out/serial.log
"$QEMU" -M raspi4b $accel -kernel "$out/obj/loader.img" -dtb "$XOP/loader/firmware/bcm2711-rpi-4-b.dtb" -m 4G \
  -display none -chardev socket,id=ser0,path="$out/serial.sock",server=on,wait=off,logfile="$L" \
  -serial chardev:ser0 -monitor unix:"$M",server,nowait \
  -netdev user,id=n0 -net nic,netdev=n0 -object filter-dump,id=f0,netdev=n0,file="$out/eth.pcap" \
  -drive if=none,id=stick,format=raw,snapshot=on,file="$img" -device usb-storage,bus=usb-bus.1,port=1,drive=stick \
  -device usb-hub,bus=usb-bus.1,port=2,id=hub1 -device usb-kbd,bus=usb-bus.1,port=2.1,id=kbd1 \
  < /dev/null > "$out/qemu.out" 2>&1 &
Q=$!
trap 'kill $Q 2>/dev/null || true' EXIT
mon() { printf '%s\n' "$1" | nc -U -w 2 "$M" >/dev/null 2>&1 || true; }
shot() { mon "screendump $out/$1.ppm"; sleep 1; sips -s format png "$out/$1.ppm" --out "$out/$1.png" >/dev/null 2>&1; }
keys() { local k; for k in "$@"; do mon "sendkey $k"; sleep ${KEY_S:-1.5}; done; }
wait_for() { # pattern timeout_s
  local end=$((SECONDS + $2))
  until grep -a -q -- "$1" "$L" 2>/dev/null; do
    [ $SECONDS -lt $end ] && kill -0 $Q 2>/dev/null || { echo "timed out waiting for: $1"; return 1; }
    sleep 1
  done
}
fail=0
wait_for 'HeadBoard.*created surface.*400x240' ${TIMEOUT:-1200} || fail=1
sleep ${SETTLE:-60}; shot home
keys down down right right right right right right; shot focus
keys ret; sleep ${APP_S:-30}; shot settings
keys down down down down down down down down down; sleep 3; shot focus-network
keys ret; sleep ${PAGE_S:-15}; shot settings-network
sleep ${TRAFFIC_S:-30}
mon quit; wait $Q 2>/dev/null || true
trap - EXIT

grep -a 'genet:\|MiniIONetworkStack\|libtvpi: configd' "$L" | cut -c1-200 || true
check() { # pattern what
  if grep -a -q -- "$1" "$L"; then echo "ok: $2"; else echo "missing: $2"; fail=1; fi
}
check 'MiniIONetworkStack: en0 in the registry, under an IOEthernetController with 52:54:00:12:34:56' 'en0 in IOKit'
check 'genet: DHCP lease: en0 10.0.2.15' "the kernel's lease"
check 'genet: DHCP: a client in user space (IPConfiguration) asks for a lease on en0' 'handover to IPConfiguration'
grep -a -q 'panic(cpu' "$L" && { echo "PANIC"; grep -a -A12 'panic(cpu' "$L" | head -30; fail=1; }
# the capture: IPConfiguration's DHCP (its xid is not the kernel's), and after it DNS answers and TCP to the outside
python3 - "$out/eth.pcap" <<'EOF' || fail=1
import struct, sys
data = open(sys.argv[1], 'rb').read()
off, frames = 24, []
while off + 16 <= len(data):
    ts, tus, incl, orig = struct.unpack('<IIII', data[off:off + 16])
    frames.append((ts + tus / 1e6, data[off + 16:off + 16 + incl]))
    off += 16 + incl
dhcp = []
for t, f in frames:
    if len(f) < 34 or f[12:14] != b'\x08\x00' or f[23] != 17:
        continue
    p = f[14 + (f[14] & 15) * 4:]
    if len(p) >= 8 + 240 and set(struct.unpack('>HH', p[:4])) == {67, 68}:
        b = p[8:]
        opts, i, mtype = b[240:], 0, 0
        while i + 1 < len(opts) and opts[i] != 255:
            if opts[i] == 0:
                i += 1; continue
            if opts[i] == 53: mtype = opts[i + 2]
            i += 2 + opts[i + 1]
        dhcp.append((t, b[4:8].hex(), mtype))
names = {1: 'DISCOVER', 2: 'OFFER', 3: 'REQUEST', 5: 'ACK', 6: 'NAK'}
xids = []
for t, x, m in dhcp:
    if x not in xids: xids.append(x)
    print('dhcp: xid %s %s' % (x, names.get(m, m)))
acks = [t for t, x, m in dhcp if m == 5 and len(xids) > 1 and x != xids[0]]
if not acks:
    print('missing: a DHCP ACK for a second client (IPConfiguration)'); sys.exit(1)
after, dns, syn, synack = acks[0], 0, 0, 0
for t, f in frames:
    if t <= after or len(f) < 34 or f[12:14] != b'\x08\x00': continue
    ihl = (f[14] & 15) * 4; p = f[14 + ihl:]; src, dst = f[26:30], f[30:34]
    if f[23] == 17 and len(p) >= 8 and struct.unpack('>H', p[:2])[0] == 53: dns += 1
    if f[23] == 6 and len(p) >= 14:
        if src[0] == 10 and dst[0] != 10 and (p[13] & 0x12) == 0x02: syn += 1
        if src[0] != 10 and (p[13] & 0x12) == 0x12: synack += 1
print('ok: IPConfiguration got a lease; after it %d DNS answers, %d TCP SYNs out, %d SYN-ACKs back (%d frames in all)'
      % (dns, syn, synack, len(frames)))
sys.exit(0 if dns > 0 and synack > 0 else 1)
EOF
[ $fail = 0 ] && echo "PASS (now look at $out/settings-network.png)" || { echo "FAIL"; exit 1; }
