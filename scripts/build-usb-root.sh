#!/bin/bash
# Assemble the local Pi 4 USB-only disk. Never select or format physical media.
# Input: a 256 MiB MBR boot image, raw HFSX tvOS root and a USB-enabled XNU.
# USB_BOOTARGS: more boot-args for the loader, e.g. exec_env=backboardd:TVPI_GL=1 (the window server on the GPU).
set -euo pipefail
source "$(dirname "$0")/env.sh"
release=$RPX_ROOT/build/pi4-release
out=$RPX_ROOT/build/usb-only
kernel=${KERNEL:-$XOP/xnu/BUILD/obj/DEVELOPMENT_ARM64_BCM2711/kernel.development.bcm2711}
mkdir -p "$out"
work=$(mktemp -d "$RPX_ROOT/build/usb-stage.XXXXXX")
trap 'if [ -n "${disk:-}" ]; then hdiutil detach "$disk" || exit 1; fi; rm -rf "$work"' EXIT
grep -aq 'usbroot: starting' "$kernel" || { echo "Rebuild XNU with USB root support first" >&2; exit 1; }
mkfile -n 4k "$work/empty.img"
make -C "$XOP/loader" BUILD_DIR="$work/obj" KERNEL="$kernel" PI4_SINGLE_CORE=0 TEST_ENTROPY=0 \
  ROOTDEV=sd0 ROOT_IMAGE="$work/empty.img" BOOTARGS="-v usbroot=1 vnet=0 launchd_unsecure_cache=1 ${USB_BOOTARGS:-}" \
  IDENTITY="$RPX_ROOT/build/identity/identity.h" SWIFTC="$SWIFTC" LLD="$LLD" OBJCOPY="$OBJCOPY" all
cp "$release/pi4-usb-boot.img" "$work/boot.img"
disk=$(hdiutil attach -nomount -imagekey diskimage-class=CRawDiskImage "$work/boot.img" | awk 'NR==1{print $1}')
[[ $disk =~ ^/dev/disk[0-9]+$ ]] || exit 1
mkdir "$work/fat"
diskutil mount -mountPoint "$work/fat" "${disk}s1"
cp -X "$work/obj/loader.img" "$work/fat/loader-usb.img"
sed -i '' 's/^kernel=.*/kernel=loader-usb.img/; /# loader-tvos.img/d; /# For CPU 0 only/d' "$work/fat/config.txt"
# (a boot image made before make-pi4-usb.sh had it)
grep -q '^arm_boost=' "$work/fat/config.txt" || sed -i '' 's/^arm_64bit=1$/&\
arm_boost=1/' "$work/fat/config.txt"
# (nor the 1080p screen, in three pages, that the kernel flips between)
sed -i '' 's/^hdmi_mode=4$/hdmi_mode=16/' "$work/fat/config.txt"
grep -q '^max_framebuffer_height=' "$work/fat/config.txt" || sed -i '' 's/^hdmi_mode=16$/&\
max_framebuffer_height=3240/' "$work/fat/config.txt"
# HDMI with sound, never DVI, whatever the screen says of itself
grep -q '^hdmi_drive=' "$work/fat/config.txt" || sed -i '' 's/^hdmi_mode=16$/&\
hdmi_drive=2/' "$work/fat/config.txt"
cat > "$work/fat/README.txt" <<'TXT'
Pi 4B 4 GB, tvOS 26.4, experimental USB boot
Use a single USB 3 flash drive in a blue port. Leave the SD slot empty.
The second partition contains tvOS. Leave the partition map unchanged.
kernel=loader-usb.img selects it. For the known-good shell use
kernel=loader-console.img instead. Switch back to resume tvOS.
TXT
diskutil unmount "${disk}s1"
diskutil mount readOnly -mountPoint "$work/fat" "${disk}s1"
cmp "$work/obj/loader.img" "$work/fat/loader-usb.img"
for line in kernel=loader-usb.img arm_boost=1 max_framebuffer_height=3240 hdmi_drive=2; do grep -qx "$line" "$work/fat/config.txt"; done
# for a TV of 4K, to put in config.txt's place (docs/TVOS-BRINGUP.md, "4K output")
sed 's/^hdmi_mode=16$/hdmi_enable_4kp60=1\
hdmi_mode=97/' "$work/fat/config.txt" > "$out/config-4k.txt"
grep -qx hdmi_mode=97 "$out/config-4k.txt"
# what a stick made earlier needs of this partition
cp "$work/fat/loader-usb.img" "$work/fat/config.txt" "$out/"
diskutil unmount "${disk}s1"
hdiutil detach "$disk"
disk=
mv "$work/boot.img" "$out/boot-partition.img"
if [ "${1:-}" != --boot-only ]; then
  python3 "$RPX_ROOT/scripts/pack-pi4-usb.py" "$out/boot-partition.img" \
    "$release/pi4-tvos-root.img" "$out/pi4-tvos-usb.img"
fi
