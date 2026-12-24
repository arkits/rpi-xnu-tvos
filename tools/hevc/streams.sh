#!/bin/bash
# Test streams for run.sh in build/hevc/streams: the format's conformance streams (from ffmpeg's test suite, some 300 MB).
# Left out: what the Pi's decoder does not do (4:2:2, 4:4:4, 12 and 16 bits, screen content).
set -euo pipefail
to=$(cd "$(dirname "$0")/../.." && pwd)/build/hevc/streams; mkdir -p "$to"; cd "$to"
from=https://fate-suite.ffmpeg.org/hevc-conformance
curl -fsSL "$from/" | grep -o 'href="[^"/?]*\.\(bit\|bin\|hevc\)"' | cut -d'"' -f2 | sort -u |
    while read -r f; do [ -s "$f" ] || echo "$f"; done | xargs -P 8 -I@ curl -fsSL -o @ "$from/@"
ls | wc -l; du -sh .
