#!/bin/bash
# fmp4.h against ffprobe: every sample's times, size, bytes, with the film in random, tiny and huge pieces. usage: fmp4.sh CLIPS
set -euo pipefail
T=$(cd "$(dirname "$0")" && pwd); cd "$1"
clang -fsanitize=address,undefined -Wall -Wextra -Wno-unused-function -o ./fmp4 "$T/fmp4.c"
bad=0
for f in v720 v360 a; do
  ffprobe -v error -show_packets -show_data_hash adler32 -of json $f.mp4 > $f.json
  for n in 0 13 1000000; do
    ./fmp4 $f.mp4 $n > samples.txt 2>/dev/null
    python3 -I - $f.json $n <<'P' || bad=1
import json, sys
want = [(float(p["pts_time"]), float(p["dts_time"]), int(p["size"]), "K" in p["flags"], p["data_hash"].split(":")[1])
        for p in json.load(open(sys.argv[1]))["packets"]]
got = [l.split() for l in open("samples.txt")]
wrong = [(w, g) for w, g in zip(want, got) if abs(w[0] - float(g[0])) > 2e-3 or abs(w[1] - float(g[1])) > 2e-3
         or w[2] != int(g[2]) or w[3] != (g[3] == "1") or w[4] != g[4]]
ok = want and len(want) == len(got) and not wrong
print("PASS" if ok else "FAIL", f"parser: {sys.argv[1][:-5]}, pieces of {sys.argv[2]}: {len(got)} of {len(want)} samples", wrong[:3] or "")
sys.exit(not ok)
P
  done
done
exit $bad
