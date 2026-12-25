#!/bin/bash
# Test the Media Source of TubeTV on the Mac, in about a minute: the parser against ffprobe, and player.html in a window behind the
# others, without sound. scripts/test-youtube.sh does the same in tvOS. usage: run.sh   env: OUT, MSE=native (WebKit's own, to compare)
set -euo pipefail
T=$(cd "$(dirname "$0")" && pwd); OUT=${OUT:-$T/../../../build/youtube-test}; mkdir -p "$OUT"; OUT=$(cd "$OUT" && pwd)
"$T/make-clips.sh" "$OUT"; cp "$T/player.html" "$OUT/"
bad=0
"$T/fmp4.sh" "$OUT" & parser=$!
"$T/build-mac.sh" "$OUT/mac"
PORT=$((20000 + RANDOM % 20000))
python3 -m http.server $PORT --bind 127.0.0.1 --directory "$OUT" >/dev/null 2>&1 & server=$!
rm -f "$OUT/in" "$OUT/player.txt"; mkfifo "$OUT/in"
"$OUT/mac" "http://127.0.0.1:$PORT/player.html" < "$OUT/in" > "$OUT/player.txt" 2>&1 & window=$!
trap 'kill $server $window 2>/dev/null || true' EXIT
exec 3> "$OUT/in"
for ((i = 0; i < 240; i++)); do
  if grep -q READY "$OUT/player.txt" && [ -z "${shot:-}" ]; then shot=1; echo "shot $OUT/player.png" >&3; fi
  grep -q RESULT "$OUT/player.txt" && break
  kill -0 $window 2>/dev/null || break
  sleep 0.5
done
wait $parser || bad=1
echo quit >&3 || true
grep -a -E '^page: (PASS|FAIL|RESULT)|^[^p]' "$OUT/player.txt" | grep -v '^loaded' || true
grep -q 'RESULT PASS' "$OUT/player.txt" || bad=1
[ $bad = 0 ] && echo PASS || { echo FAIL; exit 1; }
