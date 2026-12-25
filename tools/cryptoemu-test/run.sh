#!/bin/bash
# Compare the kernel's Cryptography Extension emulation with this Mac's CPU, and check the opcodes it decodes
# against what clang assembles.
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd); T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
cat > "$T/ops.s" <<'S'
aese v0.16b, v1.16b
aesd v0.16b, v1.16b
aesmc v0.16b, v1.16b
aesimc v0.16b, v1.16b
sha1c q0, s1, v2.4s
sha1p q0, s1, v2.4s
sha1m q0, s1, v2.4s
sha1su0 v0.4s, v1.4s, v2.4s
sha256h q0, q1, v2.4s
sha256h2 q0, q1, v2.4s
sha256su1 v0.4s, v1.4s, v2.4s
sha1h s0, s1
sha1su1 v0.4s, v1.4s
sha256su0 v0.4s, v1.4s
pmull v0.1q, v1.1d, v2.1d
pmull2 v0.1q, v1.2d, v2.2d
eor v0.16b, v1.16b, v2.16b
orr v0.16b, v1.16b, v2.16b
add v0.4s, v1.4s, v2.4s
add v0.2d, v1.2d, v2.2d
S
clang -c -arch arm64 -march=armv8-a+crypto "$T/ops.s" -o "$T/ops.o"
otool -t "$T/ops.o" | awk '/^[0-9a-f]+[ \t]/{for (i = 2; i <= NF; i++) print $i}' > "$T/asm.txt"
printf '%s\n' 4e284820 4e285820 4e286820 4e287820 5e020020 5e021020 5e022020 5e023020 5e024020 5e025020 5e026020 \
  5e280820 5e281820 5e282820 0ee2e020 4ee2e020 6e221c20 4ea21c20 4ea28420 4ee28420 > "$T/want.txt"
diff "$T/asm.txt" "$T/want.txt" && echo "opcodes: the 20 the test uses are what clang assembles"
clang -O1 -Wall -Wno-unused-function -march=armv8-a+crypto "$D/test.c" -o "$T/test" && "$T/test"
# The A64 interpreter around them (ce_step/ce_run): random instructions of every form it takes against the CPU
# (stub.s); with CRYPTOEMU_DSC set to a directory holding tvOS's libcorecrypto.dylib and libz.1.dylib (ipsw dyld
# extract), also whole functions of theirs, and the instructions of their crypto functions it would stop at.
clang -O1 -Wall -Wno-unused-function -march=armv8-a+crypto "$D/interp.c" "$D/stub.s" -o "$T/interp" && "$T/interp" ${CRYPTOEMU_DSC:+"$CRYPTOEMU_DSC"} | grep -v '^  stops at'
