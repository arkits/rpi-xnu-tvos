#!/bin/bash
# Fill a FAT32 volume (USB stick or SD card, MBR) with what a real Raspberry Pi 4 needs to boot XNU:
# the Pi firmware (pinned), config.txt, and loaders --
#   loader-console.img  XNU and a small shell root in RAM: needs nothing but this drive (the default)
#   loader-tvos.img     XNU with tvOS's root on an SD card in the Pi's own slot (build/sd/tvos.img written to it)
# usage: scripts/make-pi4-usb.sh /Volumes/NAME
# The volume must already be FAT32 on an MBR disk, e.g.  diskutil eraseDisk FAT32 RPIBOOT MBRFormat diskN
# --stage builds a local copy in build/pi4-boot without touching a drive.
# PI4_ROOT=tvos selects the SD root. PI4_SINGLE_CORE=1 restricts either root to CPU 0.
set -euo pipefail
source "$(dirname "$0")/env.sh"
root_mode=${PI4_ROOT:-console}
case "$root_mode" in
  console|tvos) ;;
  *) echo "PI4_ROOT must be console or tvos" >&2; exit 1 ;;
esac
case ${PI4_SINGLE_CORE:-0} in
  0) default_loader="loader-$root_mode.img" ;;
  1) default_loader="loader-$root_mode-1cpu.img" ;;
  *) echo "PI4_SINGLE_CORE must be 0 or 1" >&2; exit 1 ;;
esac
if [ "${1:-}" = --stage ]; then
  VOL="$RPX_ROOT/build/pi4-boot"
  mkdir -p "$VOL"
else
  VOL=${1:?usage: make-pi4-usb.sh /Volumes/NAME or --stage}
  [ -d "$VOL" ] || { echo "no volume at $VOL"; exit 1; }
  [[ "$(diskutil info "$VOL")" == *"MS-DOS FAT32"* ]] || { echo "$VOL is not FAT32"; exit 1; }
fi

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
build() { # dir rootdev root bootargs single_core
  make -C "$XOP/loader" BUILD_DIR="build/$1" PI4_SINGLE_CORE="$5" TEST_ENTROPY=0 ROOTDEV="$2" ROOT_IMAGE="$3" \
    IDENTITY="$RPX_ROOT/build/identity/identity.h" BOOTARGS="$4" SWIFTC="$SWIFTC" LLD="$LLD" OBJCOPY="$OBJCOPY" all \
    > "$RPX_ROOT/build/loader-$1.log" 2>&1 || { tail -5 "$RPX_ROOT/build/loader-$1.log"; exit 1; }
}
for single in 0 1; do
  suffix=""
  if [ "$single" = 1 ]; then suffix=-1cpu; fi
  build "pi4-console$suffix" md0 "$CONSOLE_ROOT" "-v vnet=0" "$single"
  build "pi4-tvos$suffix" sd0 "$RPX_ROOT/build/sd/empty-root.img" "-v vnet=0 sdhci=0xfe340000 sd_dma=0 launchd_unsecure_cache=1" "$single"
done

cp -X "$FW/start4.elf" "$FW/fixup4.dat" "$FW/bcm2711-rpi-4-b.dtb" "$FW/LICENCE.broadcom" "$VOL/"
mkdir -p "$VOL/overlays"; cp -X "$FW/overlays/disable-bt.dtbo" "$VOL/overlays/"
for variant in console tvos console-1cpu tvos-1cpu; do
  cp -X "$XOP/loader/build/pi4-$variant/loader.img" "$VOL/loader-$variant.img"
done
cat > "$VOL/config.txt" <<EOF
# rpi-xnu: XNU (and tvOS) on a Raspberry Pi 4. See README.txt.
[pi4]
arm_64bit=1
# the highest processor clock the board is made for (1800 MHz on later Pi 4Bs, 1500 on others)
arm_boost=1
# loader-console.img: a shell on the serial port, nothing else needed.
# loader-tvos.img: tvOS, with its root on an SD card in the Pi's slot (README.txt).
# For CPU 0 only choose loader-console-1cpu.img or loader-tvos-1cpu.img.
kernel=$default_loader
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
# HDMI 0, the port next to USB-C, at 1920x1080 and 60 Hz, even if the screen answers late. The loader asks
# for a 1920x1080 framebuffer (what tvOS draws), in three pages one under the other that the kernel flips between.
hdmi_force_hotplug=1
hdmi_group=1
hdmi_mode=16
# HDMI with sound, never DVI, whatever the screen says of itself
hdmi_drive=2
disable_overscan=1
max_framebuffer_height=3240
# For 3840x2160 at 60 Hz (a screen and a cable that can do it: the firmware's scaler stretches the same
# framebuffer), replace hdmi_mode=16 with these two lines:
#hdmi_enable_4kp60=1
#hdmi_mode=97
# show the framebuffer as opaque: XNU and tvOS leave the top byte of each pixel 0, which the
# Pi 4's display hardware would otherwise take as fully transparent (the rainbow stays)
framebuffer_ignore_alpha=1
[all]
EOF
cat > "$VOL/README.txt" <<'EOF'
rpi-xnu boot drive for a Raspberry Pi 4 (https://github.com/arkits/rpi-xnu-tvos)
======================================================================

On a Pi 4B that resets with "cpu 1 failed to boot", set the single kernel=
line in config.txt to kernel=loader-console-1cpu.img. This boots XNU on CPU 0
and leaves CPUs 1-3 parked. Look for "init: startup PASS". Then try
loader-console.img to test all four cores. Both use a RAM disk, without tvOS.

1. Console boot (kernel=loader-console.img)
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

3. tvOS boot (kernel=loader-tvos.img)
   Use a separate 32 GB or larger microSD card. The 16 GiB image exceeds
   a nominal 16 GB card. The Pi kernel cannot use a second USB stick as sd0.
   Stop QEMU and detach the image first. Double-check the card identifier.
   Writing to the whole card erases it. On the Mac, from the project directory:
       diskutil list                      # find the card: /dev/diskN
       diskutil unmountDisk /dev/diskN
       sudo dd if=build/sd/tvos.img of=/dev/rdiskN bs=4m
       sync
       diskutil eject /dev/diskN
   Put the card in the Pi's microSD slot and keep this drive in a USB port.
   Select kernel=loader-tvos.img in config.txt for a four-core boot.
   Use kernel=loader-tvos-1cpu.img for CPU 0 only.
   The card has no FAT partition, so the Pi still boots from this drive, and the
   kernel reads tvOS from the card. Keys come from the serial port (see the
   project README: scripts/tv-remote.py works over a serial adapter too).

If it stops somewhere, a photo of the screen (or the serial log) says where.
EOF
if [ "$1" != --stage ]; then
  dot_clean -m "$VOL" 2>/dev/null || true
  sync
fi
echo "done: $VOL"; ls -la "$VOL"
