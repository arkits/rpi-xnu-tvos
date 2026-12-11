# Source this: shared build environment for the rpi-xnu project.
export RPX_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")/.." && pwd)"
export XOP="$RPX_ROOT/src/xnu-on-pi"            # tansanrao/xnu-on-pi superproject (our base)
export KDKROOT="$RPX_ROOT/deps/KDK_26.5_25F71.kdk"
export RC_DARWIN_KERNEL_VERSION=25.5.0
export AVAILABILITY_PL_OVERRIDE="$XOP/AvailabilityVersions/dst/usr/local/libexec/availability.pl"
export USER_SDK=/Library/Developer/CommandLineTools/SDKs/MacOSX26.5.sdk
export LLD=/opt/homebrew/opt/lld/bin/ld.lld
export OBJCOPY=/opt/homebrew/opt/llvm/bin/llvm-objcopy
export QEMU=qemu-system-aarch64
export SWIFTC="$RPX_ROOT/deps/swift-toolchain/usr/bin/swiftc"
