# Source this: shared build environment for the rpi-xnu project.
export RPX_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")/.." && pwd)"
export XOP="$RPX_ROOT/src/xnu-on-pi"            # tansanrao/xnu-on-pi superproject (our base)
export KDKROOT="$RPX_ROOT/deps/KDK_26.5_25F71.kdk"
export RC_DARWIN_KERNEL_VERSION=25.5.0
export AVAILABILITY_PL_OVERRIDE="$XOP/AvailabilityVersions/dst/usr/local/libexec/availability.pl"
export USER_SDK=/Library/Developer/CommandLineTools/SDKs/MacOSX26.5.sdk
export LLD=/opt/homebrew/opt/lld/bin/ld.lld
export OBJCOPY=/opt/homebrew/opt/llvm/bin/llvm-objcopy
# quiet CMD...: run it without its output, unless it fails: then all of the output goes to stderr, and its status is returned.
quiet() {
  local out rc=0
  out=$("$@" 2>&1) || rc=$?
  [ $rc = 0 ] || printf '%s\nfailed (exit %s): %s\n' "$out" "$rc" "$*" >&2
  return $rc
}
# QEMU: the one scripts/build-qemu.sh builds (its SD controller offers DMA) if it is there, else Homebrew's.
if [ -z "${QEMU:-}" ]; then
  if [ -x "$RPX_ROOT/deps/qemu-src/build/qemu-system-aarch64" ]; then
    export QEMU="$RPX_ROOT/deps/qemu-src/build/qemu-system-aarch64"
  else
    export QEMU=qemu-system-aarch64
  fi
fi
# The model of the Pi's HEVC decoder for it (tools/hevc/build.sh); RPX_HEVC_MODEL= : a Pi without one
if [ -z "${RPX_HEVC_MODEL+set}" ] && [ -f "$RPX_ROOT/build/hevc/libhevcmodel.dylib" ]; then
  export RPX_HEVC_MODEL="$RPX_ROOT/build/hevc/libhevcmodel.dylib"
fi
export SWIFTC="$RPX_ROOT/deps/swift-toolchain/usr/bin/swiftc"
