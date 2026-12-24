#!/bin/bash
# The Debug app's test films, made with ffmpeg (brew install ffmpeg): NAME.mp4, and NAME.crc with a CRC-32 of every frame as
# ffmpeg decodes it (little-endian words, in the order they are shown; the bytes are NV12's, or P010's for 10 bits).
# H.264 and HEVC decoders have no freedom in their results: a frame with another CRC is wrong.
# usage: make-clips.sh OUTDIR      (kept if they are there already)
set -euo pipefail
OUT=$1; mkdir -p "$OUT"
command -v ffmpeg >/dev/null || { echo "no ffmpeg: the Debug app is built without its test films" >&2; exit 0; }
clip() { # NAME SIZE SECONDS PIXEL_FORMAT CODEC OPTIONS...
  local name=$1 size=$2 s=$3 pix=$4 codec=$5; shift 5
  [ ! -s "$OUT/$name.crc" ] || return 0
  local raw=nv12; [ "$pix" = yuv420p ] || raw=p010le
  # something to do for a decoder: a zoom with fine detail, moving bars and digits, and some film grain
  ffmpeg -v error -y -f lavfi -i "mandelbrot=size=$size:rate=24:start_scale=0.02:end_pts=400" \
    -f lavfi -i "testsrc2=size=640x360:rate=24" \
    -filter_complex "[0][1]overlay=x='mod(t*200,W-w)':y='(H-h)/2',noise=alls=6:allf=t,format=$pix" \
    -t "$s" -c:v "$codec" "$@" -movflags +faststart "$OUT/$name.mp4" 2>&1 | grep -v 'x265 \[' || true
  ffmpeg -v error -i "$OUT/$name.mp4" -f rawvideo -pix_fmt $raw - | python3 -c '
import struct, sys, zlib
n = int(sys.argv[1])
while len(f := sys.stdin.buffer.read(n)) == n:
    sys.stdout.buffer.write(struct.pack("<I", zlib.crc32(f)))' \
    $(( ${size%x*} * ${size#*x} * 3 / 2 * ($([ $raw = nv12 ] && echo 1 || echo 2)) )) > "$OUT/$name.crc"
  echo "$name: $(($(stat -f %z "$OUT/$name.crc") / 4)) frames, $(($(stat -f %z "$OUT/$name.mp4") * 8 / s / 1000)) kbit/s"
}
hevc="-tag:v hvc1 -x265-params log-level=none"
clip h264-1080p     1920x1080 5 yuv420p     libx264 -preset medium -b:v 8M -maxrate 12M -bufsize 16M
clip h264-720p      1280x720  5 yuv420p     libx264 -preset medium -b:v 4M
clip hevc-1080p     1920x1080 5 yuv420p     libx265 -preset medium -b:v 5M $hevc
clip hevc-1080p-10  1920x1080 5 yuv420p10le libx265 -preset medium -b:v 5M $hevc
clip hevc-2160p-10  3840x2160 2 yuv420p10le libx265 -preset fast   -b:v 16M $hevc
