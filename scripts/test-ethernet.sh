#!/bin/bash
# Test the Pi 4's Ethernet driver (bsd/dev/arm/bcm_genet.c and its DHCP client, tvpi_dhcp.h) on QEMU: the console
# root with vnet=0, QEMU's model of GENET v5 and its BCM54213PE PHY at 0xfd580000 (patches/qemu-pi4-genet.patch,
# RPX_GENET=1) on user networking. The kernel's self-test (nettest=1) pings the router once it has a lease and
# fetches two files from an HTTP server this script runs on the host (slirp's 10.0.2.2 is the host): a page with a
# random token, then 2 MiB of random bytes, enough to go round both 128-descriptor rings many times.
# Checks on the serial log: the PHY found and the link up, a DHCP lease (10.0.2.15 from slirp), the ping
# answered, the token received over TCP, and the big file's length and FNV-1a hash. Prints PASS or FAIL.
# Needs scripts/build-kernel.sh, scripts/build-qemu.sh and $RPX_ROOT/build/console-12m.hfs (as test-pi4-cpus.sh).
# Results: build/qemu-ethernet/{serial.log,eth.pcap,make.log,qemu.out}
set -euo pipefail
source "$(dirname "$0")/env.sh"
out=$RPX_ROOT/build/qemu-ethernet
mkdir -p "$out/www"
rm -f "$out"/{serial.log,eth.pcap,qemu.out,m.sock,serial.sock,screen.*}
token="genet-$(od -An -N8 -tx1 /dev/urandom | tr -d ' \n')"
echo "$token" > "$out/www/hello.txt"
head -c 2097152 /dev/urandom > "$out/www/big.bin"
big_fnv=$(python3 -c 'import sys
h = 2166136261
for b in open(sys.argv[1], "rb").read():
    h = ((h ^ b) * 16777619) & 0xffffffff
print("%08x" % h)' "$out/www/big.bin")
port=$(python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])')

make -C "$XOP/loader" BUILD_DIR="$out/obj" TEST_ENTROPY=1 ROOT_IMAGE="$RPX_ROOT/build/console-12m.hfs" ROOTDEV=md0 \
  BOOTARGS="-v vnet=0 nettest=1 nettest_http=10.0.2.2:$port/hello.txt,10.0.2.2:$port/big.bin" \
  IDENTITY="$RPX_ROOT/build/identity/identity.h" SWIFTC="$SWIFTC" LLD="$LLD" OBJCOPY="$OBJCOPY" \
  all > "$out/make.log" 2>&1 || { tail "$out/make.log"; echo FAIL; exit 1; }

python3 -m http.server "$port" --bind 127.0.0.1 --directory "$out/www" > "$out/http.log" 2>&1 &
H=$!
trap 'kill $H 2>/dev/null || true' EXIT
export RPX_GENET=1 RPX_GIC_SECURITY=1 RPX_RASPI4B_REV=0xc03114
QEMU_EXTRA="-m 4G -netdev user,id=n0 -net nic,netdev=n0 -object filter-dump,id=f0,netdev=n0,file=$out/eth.pcap" \
  QEMU_OUT="$out" "$RPX_ROOT/scripts/qemu-run.sh" 'nettest: done\|panic(cpu' 240 "$out/obj/loader.img"

L=$out/serial.log
grep -a 'genet:\|nettest:' "$L" || true
fail=0
check() { # pattern what
  if grep -a -q -- "$1" "$L"; then echo "ok: $2"; else echo "missing: $2"; fail=1; fi
}
check 'genet: PHY 600d:84a2 at MDIO address 1' 'BCM54213PE found over MDIO'
check 'genet: en0 on GENET v5' 'en0 attached'
check 'genet: link up, 1000 Mb/s full duplex' 'link up'
check 'genet: DHCP lease: en0 10.0.2.15 netmask 255.255.255.0 router 10.0.2.2 DNS 10.0.2.3' 'DHCP lease from slirp'
check 'nettest: ping 10.0.2.2: [123]/3 replies' 'ping to the router answered'
check "nettest: http 10.0.2.2:$port/hello.txt: HTTP/1.0 200 OK.*body: $token" 'page fetched over TCP'
check "nettest: http 10.0.2.2:$port/big.bin: HTTP/1.0 200 OK.*body 2097152 bytes fnv1a $big_fnv" '2 MiB fetched intact'
check 'nettest: done: .* 0 rx errors' 'no receive errors'
if grep -a -q 'tvpi_vnet: en0' "$L"; then echo "tvpi_vnet attached en0 too"; fail=1; fi
if grep -a -q 'panic(cpu' "$L"; then echo "PANIC"; fail=1; fi
[ $fail = 0 ] && echo "PASS" || { echo "FAIL"; exit 1; }
