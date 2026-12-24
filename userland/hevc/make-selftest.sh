#!/bin/bash
# Make selftest.h: two films of a few small pictures (8 and 10 bits), with a checksum of each picture as ffmpeg decodes it.
# The plug-in decodes them on the hardware before it takes any film. Only needed again to change them.
# usage: make-selftest.sh > selftest.h
set -euo pipefail
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
for b in 8 10; do
  pix=yuv420p; raw=nv12; [ $b = 8 ] || { pix=yuv420p10le; raw=p010le; }
  ffmpeg -v error -f lavfi -i "testsrc2=size=208x144:rate=24" -vf "noise=alls=4:allf=t:all_seed=7,format=$pix" -frames:v 5 -c:v libx265 \
    -preset slow -crf 30 -tag:v hvc1 -x265-params "log-level=none:keyint=5:bframes=2:info=0:hash=0" "$T/$b.mp4" 2>/dev/null
  ffmpeg -v error -i "$T/$b.mp4" -c copy -bsf:v hevc_mp4toannexb "$T/$b.hevc"
  ffmpeg -v error -i "$T/$b.mp4" -f rawvideo -pix_fmt $raw "$T/$b.raw"
done
python3 - "$T" <<'P'
import re, sys, zlib
print("/* Made by make-selftest.sh: raw streams, and zlib's CRC-32 of each picture (NV12, or P010) in the order they are shown */")
print("enum { SELFTEST_WIDTH = 208, SELFTEST_HEIGHT = 144, SELFTEST_PICTURES = 5 };")
for b in (8, 10):
    raw = open(f"{sys.argv[1]}/{b}.raw", "rb").read()
    n = 208 * 144 * 3 // 2 * (1 if b == 8 else 2)
    assert len(raw) == 5 * n
    print(f"static const uint32_t selftest_crc{b}[SELFTEST_PICTURES] = {{ " + ", ".join(f"0x{zlib.crc32(raw[i*n:(i+1)*n]):08x}" for i in range(5)) + " };")
    # each NAL after its length, as in a film's packets; a zero length: the packet's end
    s = open(f"{sys.argv[1]}/{b}.hevc", "rb").read()
    out, first = b"", True
    for nal in re.split(b"\0\0\0?\1", s)[1:]:
        kind = nal[0] >> 1 & 63
        if kind < 32 and nal[2] & 0x80 and not first:
            out += bytes(4)
        if kind < 32:
            first = False
        if kind != 39:
            out += len(nal).to_bytes(4, "big") + nal
    out += bytes(4)
    print(f"static const uint8_t selftest_film{b}[{len(out)}] = {{")
    for i in range(0, len(out), 24):
        print("\t" + ",".join(f"{x}" for x in out[i:i+24]) + ",")
    print("};")
P
