#!/bin/bash
# The films tests/player.html plays: 20 s, fragmented as YouTube's are (a moof and mdat every 2 s, no duration in the header).
# usage: make-clips.sh DIR
set -euo pipefail
mkdir -p "$1"; cd "$1"
frag='-movflags +frag_keyframe+empty_moov+default_base_moof -y'
film() { # size name bits
  [ -s "$2.mp4" ] || ffmpeg -v error -f lavfi -i "testsrc2=size=$1:rate=30:duration=20" -pix_fmt yuv420p -c:v libx264 -b:v "$3" -g 60 -keyint_min 60 -sc_threshold 0 $frag "$2.mp4"
}
film 1280x720 v720 1500k
film 640x360 v360 500k
[ -s a.mp4 ] || ffmpeg -v error -f lavfi -i "sine=frequency=440:duration=20" -ac 2 -c:a aac -b:a 128k ${frag/+frag_keyframe/} -frag_duration 2000000 a.mp4
