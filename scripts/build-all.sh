#!/bin/bash
# End-to-end build: Pi 4 XNU kernel + Darwin runtime + zsh console root + loader image.
# Prerequisites (see README.md): Xcode 27.x, CLT with MacOSX26.5.sdk, deps/KDK_26.5_25F71.kdk,
# deps/swift-toolchain, brew qemu lld llvm, and src/xnu-on-pi with submodules (full history).
set -euo pipefail
source "$(dirname "$0")/env.sh"
cd "$XOP"
step() { printf '\n== %s\n' "$*"; }

step "AvailabilityVersions (host availability.pl + headers)"
[ -x "$AVAILABILITY_PL_OVERRIDE" ] || make -C AvailabilityVersions install > "$RPX_ROOT/build-av.log" 2>&1

step "BearSSL kernel archive"
make -f support/bearssl.mk -j8 > "$RPX_ROOT/build-bearssl.log" 2>&1

step "XNU exported headers"
make -f support/kernel.mk headers > "$RPX_ROOT/build-headers.log" 2>&1

step "libfirehose_kernel.a for Cortex-A72"
if [ ! -f libdispatch/dst-a72/usr/local/lib/kernel/libfirehose_kernel.a ]; then
  X=$XOP/xnu/BUILD/obj/EXPORT_HDRS; S='$(SDKROOT)/System/Library/Frameworks/Kernel.framework'
  (cd libdispatch && xcodebuild -project libdispatch.xcodeproj -target libfirehose_kernel -configuration Release \
    SDKROOT=macosx ARCHS=arm64 ONLY_ACTIVE_ARCH=NO CODE_SIGNING_ALLOWED=NO \
    OBJROOT=$PWD/obj-a72 SYMROOT=$PWD/sym-a72 DSTROOT=$PWD/dst-a72 \
    'OTHER_CFLAGS=-mkernel -nostdinc -Wno-packed -mcpu=cortex-a72' \
    "HEADER_SEARCH_PATHS=\$(PROJECT_DIR) $XOP/libplatform/private $X/libkern $X/libkern/firehose $S/PrivateHeaders $S/Headers $X/osfmk" \
    install > "$RPX_ROOT/build-firehose.log" 2>&1)
  mv libdispatch/dst-a72/usr/local/lib/kernel/liblibfirehose_kernel.a libdispatch/dst-a72/usr/local/lib/kernel/libfirehose_kernel.a
fi

step "XNU objects (first pass; the link may fail until the kext archives exist)"
"$RPX_ROOT/scripts/build-kernel.sh" >/dev/null 2>&1 || true

step "libpthread/HFS kernel archives (built with XNU's own flags)"
"$RPX_ROOT/scripts/build-kernel-archives.sh"

step "XNU kernel link"
"$RPX_ROOT/scripts/build-kernel.sh"

step "Darwin runtime (libSystem, dyld, ...)"
make -f support/runtime.mk all > "$RPX_ROOT/build-runtime.log" 2>&1

step "Console userland + 16 MiB HFS+ root"
make -f support/console.mk root > "$RPX_ROOT/build-console.log" 2>&1

step "Loader image"
make -C loader TEST_ENTROPY=1 ROOT_IMAGE=../build/root/console.hfs SWIFTC="$SWIFTC" LLD="$LLD" OBJCOPY="$OBJCOPY" all > "$RPX_ROOT/build-loader.log" 2>&1
ls -la loader/build/loader.img
echo "Run: scripts/qemu-run.sh   (headless + screenshot)   or   make -C $XOP/loader run   (serial on stdio)"
