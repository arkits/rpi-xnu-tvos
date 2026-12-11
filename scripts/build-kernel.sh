#!/bin/bash
# Build the XNU kernel for BOARD (BCM2711 = Pi 4 / QEMU raspi4b). Log: $RPX_ROOT/build-kernel.log
set -euo pipefail
source "$(dirname "$0")/env.sh"
BOARD=${BOARD:-BCM2711}
W="-Wno-missing-prototypes -Wno-comma -Wno-unreachable-code -Wno-unused-macros -Wno-extra-semi-stmt -Wno-switch-enum -Wno-cast-qual -Wno-double-promotion -Wno-float-conversion -Wno-old-style-cast -Wno-cast-align -Wno-format-nonliteral -Wno-missing-noreturn -Wno-unused-parameter -Wno-shadow -Wno-sign-conversion -Wno-shorten-64-to-32 -Wno-implicit-int-conversion -Wno-unused-function -Wno-unused-variable -Wno-missing-include-dirs -Wno-reserved-identifier -Wno-unused-but-set-variable -Wno-pointer-to-int-cast -Wno-void-pointer-to-int-cast -Wno-implicit-int-float-conversion -Wno-gnu-folding-constant -I$XOP/libdispatch/dst-a72/usr/local/include/kernel"
cd "$XOP"
make -f support/kernel.mk all BOARD=$BOARD WARNINGS="$W" MAKEJOBS=-j${JOBS:-12} > "$RPX_ROOT/build-kernel.log" 2>&1 || {
  grep -E "error:|Error [0-9]|Undefined|undefined" "$RPX_ROOT/build-kernel.log" | head -20 | cut -c1-300; exit 1; }
ls -la "$XOP/xnu/BUILD/obj/DEVELOPMENT_ARM64_$BOARD/kernel.development.$(echo $BOARD | tr A-Z a-z)"
