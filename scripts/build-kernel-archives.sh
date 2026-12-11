#!/bin/bash
# Build libpthread_kernel.a and libhfs_kernel.a using XNU's own BSD compile flags.
# Run after the XNU objects are compiled (BUILD/obj/DEVELOPMENT_ARM64_BCM2711/bsd/DEVELOPMENT/.CFLAGS exists).
set -euo pipefail
source "$(dirname "$0")/env.sh"
BOARD=${BOARD:-BCM2711}
OBJ=$XOP/xnu/BUILD/obj/DEVELOPMENT_ARM64_$BOARD/bsd/DEVELOPMENT
FLAGS=$(sed -E "s/-DCONFIG_NMBCLUSTERS=\(\(1024 \* 256\) \/ MCLBYTES\)/'-DCONFIG_NMBCLUSTERS=((1024 * 256) \/ MCLBYTES)'/" "$OBJ/.CFLAGS")
AR=$(xcrun --find ar)
cd "$OBJ"   # XNU flags use -I. for generated config headers

build() { # name outdir extra-flags sources...
  local name=$1 out=$2 extra=$3; shift 3
  rm -rf "$out"; mkdir -p "$out"
  local objs=()
  for src in "$@"; do
    local o="$out/$(basename "${src%.*}").o"
    case $src in *.cpp) lang="-x c++ -std=gnu++20 -fno-exceptions -fno-rtti";; *) lang="-std=gnu11";; esac
    eval "$FLAGS $lang $extra -w -c \"$src\" -o \"$o\""
    objs+=("$o")
  done
  "$AR" rcs "$out/lib${name}_kernel.a" "${objs[@]}"
  echo "built $out/lib${name}_kernel.a (${#objs[@]} objects)"
}

PT=$XOP/libpthread
FULLFLAGS=$FLAGS
# pthread's kernel half is built like an external kext: no in-tree BSD-private view.
# pthread's kernel half is a kext in Apple's build: KERNEL_PRIVATE view only, no in-tree XNU/BSD-private view.
FLAGS=$(echo "$FULLFLAGS" | sed -E -e 's/ -D(XNU_KERNEL_PRIVATE|BSD_KERNEL_PRIVATE|BSD_BUILD|MACH_KERNEL|_KERNEL_BUILD|KERNEL_BUILD)( |$)/ /g' -e "s| -I$XOP/xnu/bsd | |")
build pthread "$XOP/build/pthread" \
  "-idirafter $RPX_ROOT/deps/kernel-extra-include -Wno-int-conversion -Wno-error -DNEEDS_SCHED_CALL_T -D__PTHREAD_EXPOSE_INTERNALS__ -Dpthread_kern=pthread_kec_callbacks -Dcurrent_uthread=pthread_kec_current_uthread -I$PT/private -I$PT/include -I$PT" \
  $PT/kern/kern_init.c $PT/kern/kern_support.c $PT/kern/kern_synch.c

# HFS is also a kext in Apple's build: same KERNEL_PRIVATE view.
HFS=$XOP/hfs
HFS_FLAGS="-Wno-error -Wno-incompatible-pointer-types -Wno-deprecated-declarations -DDRIVER_PRIVATE -DPRIVATE -idirafter $RPX_ROOT/deps/kernel-extra-include -DCONFIG_HFS_STATIC=1 -DHFS_COMPRESSION=0 -DFIFO=0 -DQUOTA=0 -DNAMEDSTREAMS=0 -DCONFIG_HFS_DIRLINK=0 -DCONFIG_SEARCHFS=0 -DCONFIG_PROTECT=0 -UTARGET_OS_OSX -DTARGET_OS_OSX=0 -DTARGET_OS_IPHONE=0 -I$HFS/core"
build hfs "$XOP/build/hfs" "$HFS_FLAGS" $HFS/core/*.c $HFS/core/hfs_iokit.cpp

# hfs_encodings is a separate kext upstream; fold it into the same archive.
for src in $HFS/hfs_encodings/*.c; do
  o="$XOP/build/hfs/enc_$(basename "${src%.c}").o"
  eval "$FLAGS -std=gnu11 $HFS_FLAGS -Dhfs_allocated=hfs_encodings_allocated -w -c \"$src\" -o \"$o\""
  "$AR" rs "$XOP/build/hfs/libhfs_kernel.a" "$o" 2>/dev/null
done
echo "added hfs_encodings to libhfs_kernel.a"

# hfs_iokit.cpp subclasses IOKit classes: it must see the in-kernel vtable layout (XNU_KERNEL_PRIVATE).
eval "$FULLFLAGS -x c++ -std=gnu++20 -fno-exceptions -fno-rtti $HFS_FLAGS -w -c \"$HFS/core/hfs_iokit.cpp\" -o \"$XOP/build/hfs/hfs_iokit.o\""
"$AR" rs "$XOP/build/hfs/libhfs_kernel.a" "$XOP/build/hfs/hfs_iokit.o" 2>/dev/null
echo "rebuilt hfs_iokit.o with in-kernel C++ view"
