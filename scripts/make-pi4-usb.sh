#!/bin/bash
# Fill a FAT32 volume (USB stick or SD card, MBR) with what a real Raspberry Pi 4 needs to boot XNU:
# the Pi firmware (pinned), config.txt, and two loaders --
#   loader-console.img  XNU and a small shell root in RAM: needs nothing but this drive (the default)
#   loader-tvos.img     XNU with tvOS's root on an SD card in the Pi's own slot (build/sd/tvos.img written to it)
# usage: scripts/make-pi4-usb.sh /Volumes/NAME
# The volume must already be FAT32 on an MBR disk, e.g.  diskutil eraseDisk FAT32 RPIBOOT MBRFormat diskN
# Untested on hardware so far: see the drive's README.txt and docs/TVOS-BRINGUP.md, section 19.
set -euo pipefail
source "$(dirname "$0")/env.sh"
VOL=${1:?usage: make-pi4-usb.sh /Volumes/NAME}
[ -d "$VOL" ] || { echo "no volume at $VOL"; exit 1; }
[[ "$(diskutil info "$VOL")" == *"MS-DOS FAT32"* ]] || { echo "$VOL is not FAT32"; exit 1; }

FW=$RPX_ROOT/deps/pi-firmware; REV=2768f6105ab38838934f9cfb3c5e5c16326d8a01
mkdir -p "$FW/overlays"
for f in start4.elf fixup4.dat bcm2711-rpi-4-b.dtb overlays/disable-bt.dtbo LICENCE.broadcom; do
  [ -s "$FW/$f" ] || curl -fsSL --retry 3 "https://raw.githubusercontent.com/raspberrypi/firmware/$REV/boot/$f" -o "$FW/$f"
done

# The console root must fit below the kernel at 32 MiB with the kernel (17 MiB): 12 MiB, not the usual 16.
CONSOLE_ROOT=$RPX_ROOT/build/console-12m.hfs
[ -f "$CONSOLE_ROOT" ] || python3 "$XOP/support/root-image.py" --tree "$XOP/build/root/console-tree" --output "$CONSOLE_ROOT" --size 12m
[ -f "$RPX_ROOT/build/sd/empty-root.img" ] || mkfile -n 4k "$RPX_ROOT/build/sd/empty-root.img"
# TEST_ENTROPY=0: the real RNG200, which QEMU lacks. -v: the kernel's log on HDMI as it boots.
# vnet=0: 0xFD580000 is QEMU's virtio slot but a real Pi's GENET, not to be probed.
# The tvOS loader reads the card through EMMC2 (0xFE340000, the Pi 4's SD slot) by programmed I/O.
build() { # dir rootdev root bootargs
  make -C "$XOP/loader" BUILD_DIR="build/$1" TEST_ENTROPY=0 ROOTDEV="$2" ROOT_IMAGE="$3" \
    IDENTITY="$RPX_ROOT/build/identity/identity.h" BOOTARGS="$4" SWIFTC="$SWIFTC" LLD="$LLD" OBJCOPY="$OBJCOPY" all \
    > "$RPX_ROOT/build/loader-$1.log" 2>&1 || { tail -5 "$RPX_ROOT/build/loader-$1.log"; exit 1; }
}
build pi4-console md0 "$CONSOLE_ROOT" "-v vnet=0"
build pi4-tvos sd0 "$RPX_ROOT/build/sd/empty-root.img" "-v vnet=0 sdhci=0xfe340000 sd_dma=0 launchd_unsecure_cache=1"

cp -X "$FW/start4.elf" "$FW/fixup4.dat" "$FW/bcm2711-rpi-4-b.dtb" "$FW/LICENCE.broadcom" "$VOL/"
mkdir -p "$VOL/overlays"; cp -X "$FW/overlays/disable-bt.dtbo" "$VOL/overlays/"
cp -X "$XOP/loader/build/pi4-console/loader.img" "$VOL/loader-console.img"
cp -X "$XOP/loader/build/pi4-tvos/loader.img" "$VOL/loader-tvos.img"
cat > "$VOL/config.txt" <<'EOF'
# rpi-xnu: XNU (and tvOS) on a Raspberry Pi 4. See README.txt.
[pi4]
arm_64bit=1
# loader-console.img: a shell on the serial port, nothing else needed.
# loader-tvos.img: tvOS, with its root on an SD card in the Pi's slot (README.txt).
kernel=loader-console.img
#kernel=loader-tvos.img
kernel_address=0x80000
device_tree=bcm2711-rpi-4-b.dtb
# above the loader and the kernel it unpacks (32 MiB on)
device_tree_address=0x10000000
# the PL011 on GPIO 14/15 at 115200 (Bluetooth gives it up)
enable_uart=1
dtoverlay=disable-bt
uart_2ndstage=1
os_check=0
auto_initramfs=0
camera_auto_detect=0
display_auto_detect=0
# a 1280x720 framebuffer on HDMI 0, the port next to USB-C, even if the screen answers late
hdmi_force_hotplug=1
hdmi_group=1
hdmi_mode=4
disable_overscan=1
# show the framebuffer as opaque: XNU and tvOS leave the top byte of each pixel 0, which the
# Pi 4's display hardware would otherwise take as fully transparent (the rainbow stays)
framebuffer_ignore_alpha=1
[all]
EOF
cat > "$VOL/README.txt" <<'EOF'
rpi-xnu boot drive for a Raspberry Pi 4 (https://github.com/arkits/rpi-xnu-tvos)
======================================================================

This has NOT run on a real Pi 4 yet: everything here was tested only in QEMU's raspi4b.
What to expect, and what to report back:

1. Boot
   Plug this drive into a USB port of a Pi 4 with no SD card in it (or a card that
   isn't bootable) and power on. A Pi 4 bootloader from 2020 or later tries the SD
   slot first, then USB. If it never boots from USB, update the bootloader with
   Raspberry Pi Imager (Misc utility images > Bootloader > USB Boot).

2. What you should see
   HDMI 0 (the port next to USB-C), 1280x720: the rainbow screen, then XNU's kernel
   log scrolling (white text on black, boot-arg -v). It stops scrolling once the
   system is up; that is expected for the console build.
   Serial: a 3.3 V USB-serial adapter on GPIO 14 (TX, pin 8), GPIO 15 (RX, pin 10)
   and ground (pin 6), 115200 8N1, shows the whole log and ends at a "darwin#"
   shell you can type into.

3. tvOS (optional)
   Write the tvOS image to an SD card of 16 GB or more on the Mac:
       diskutil list                      # find the card: /dev/diskN
       diskutil unmountDisk /dev/diskN
       sudo dd if=build/sd/tvos.img of=/dev/rdiskN bs=4m
   Put the card in the Pi, keep this drive in a USB port, and in config.txt use
       kernel=loader-tvos.img
   The card has no FAT partition, so the Pi still boots from this drive, and the
   kernel reads tvOS from the card. Keys come from the serial port (see the
   project README: scripts/tv-remote.py works over a serial adapter too).

If it stops somewhere, a photo of the screen (or the serial log) says where.
EOF
dot_clean -m "$VOL" 2>/dev/null || true; sync
echo "done: $VOL"; ls -la "$VOL"
