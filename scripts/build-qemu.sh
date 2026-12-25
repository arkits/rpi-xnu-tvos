#!/bin/bash
# Build QEMU 11.1.4 for aarch64 with patches/qemu-raspi.patch: raspi4b's SD controllers advertise
# SDMA and ADMA2, so the kernel's driver (bsd/dev/arm/bcm_sdhci.c) moves a request with one command instead of
# one register access per 4 bytes -- the difference between minutes and seconds of disk reading under HVF.
# patches/qemu-hvf-dirty.patch: a guest write to the last page of RAM (the framebuffer's) crashed QEMU under HVF;
# and memory regions that end inside one of the Mac's 16 KB pages are given to HVF by whole pages only.
# patches/qemu-a72-nocrypto.patch: the Pi 4's A72 has no AES/SHA/PMULL instructions; QEMU's had them.
# patches/qemu-pi4-v3d.patch: a small model of the Pi 4's V3D GPU (power, ident, MMU, TFU; control lists end without
# drawing), for scripts/test-v3d.sh and scripts/test-gl.sh.
# patches/qemu-pi4-hvs.patch: a model of the Pi 4's display controller (the HVS): the firmware's display list for its
# framebuffer, and the plane's address latched at each refresh and shown, so that the kernel's HVS scanout can be tested.
# patches/qemu-pi4-genet.patch: the Pi 4's Ethernet, GENET v5 and its BCM54213PE PHY, at 0xfd580000 in place of the
# virtio-net slot when RPX_GENET=1 (with -nic user), for the kernel's bcm_genet.c and scripts/test-ethernet.sh.
# patches/qemu-pi4-audio.patch: HDMI 0's registers and its sound FIFO, filled by the DMA controller at 48 kHz; with
# RPX_HDMI_AUDIO=FILE what arrives there goes to that file, for scripts/test-sound.sh.
# patches/qemu-pi4-timebase.patch: the prescaler before the cores' counter, with which the loader makes it run at 24 MHz.
# patches/qemu-pi4-film.patch: the HVS's other display lists: planes of films (YCbCr, 8 and 10 bits, in rows or columns, scaled)
# and the interface over them, for scripts/test-video.sh; a list the hardware would not show is told: "hvs: BAD LIST".
# patches/qemu-pi4-hevc.patch: the Pi 4's HEVC decoder, with ffmpeg's libraries behind it (tools/hevc/build.sh, made here
# too): there when RPX_HEVC_MODEL names that library, as scripts/env.sh does if it exists.
# patches/qemu-pi4-screen.patch: RPX_HVS_SCREEN=3840x2160, a TV of 4K on which the firmware's framebuffer is made larger, as by
# the Pi's firmware; RPX_EDID=FILE, what the TV tells of itself; and the display controller's line memory, checked.
# patches/qemu-dma-check.patch: for tools/cachecheck: a plugin hears of every device's reads and writes of RAM, and of a
# page's memory type; and DC by address faults on an address that is not mapped, as the hardware's does.
# The result, deps/qemu-src/build/qemu-system-aarch64, is what scripts/env.sh picks when it exists.
set -eu
source "$(dirname "$0")/env.sh"
V=11.1.4; D=$RPX_ROOT/deps/qemu-src
mkdir -p "$D"
[ -f "$D/qemu-$V.tar.xz" ] || curl -fL -o "$D/qemu-$V.tar.xz" "https://download.qemu.org/qemu-$V.tar.xz"
if [ ! -d "$D/qemu-$V" ]; then
  tar -xJf "$D/qemu-$V.tar.xz" -C "$D"
fi
if ! grep -q rpi-xnu "$D/qemu-$V/hw/arm/raspi4b.c"; then
  patch -d "$D/qemu-$V" -p1 < "$RPX_ROOT/patches/qemu-raspi.patch"
fi
if ! grep -q RPX_XHCI "$D/qemu-$V/hw/arm/raspi4b.c"; then
  patch -d "$D/qemu-$V" -p1 < "$RPX_ROOT/patches/qemu-pi4-xhci.patch"
fi
if [ ! -f "$D/qemu-$V/hw/misc/bcm2711_v3d.c" ]; then
  patch -d "$D/qemu-$V" -p1 < "$RPX_ROOT/patches/qemu-pi4-v3d.patch"
fi
if ! grep -q bcm2711-hvs "$D/qemu-$V/hw/arm/raspi4b.c"; then
  patch -d "$D/qemu-$V" -p1 < "$RPX_ROOT/patches/qemu-pi4-hvs.patch"
fi
if [ ! -f "$D/qemu-$V/hw/net/bcm2711_genet.c" ]; then
  patch -d "$D/qemu-$V" -p1 < "$RPX_ROOT/patches/qemu-pi4-genet.patch"
fi
if ! grep -q rpi-xnu "$D/qemu-$V/target/arm/tcg/cpu64.c"; then
  patch -d "$D/qemu-$V" -p1 < "$RPX_ROOT/patches/qemu-a72-nocrypto.patch"
fi
if ! grep -q rpi-xnu "$D/qemu-$V/target/arm/hvf/hvf.c"; then
  patch -d "$D/qemu-$V" -p1 < "$RPX_ROOT/patches/qemu-hvf-dirty.patch"
fi
if ! grep -q tvpi_dma_hook "$D/qemu-$V/system/physmem.c"; then
  patch -d "$D/qemu-$V" -p1 < "$RPX_ROOT/patches/qemu-dma-check.patch"
fi
if ! grep -q RPX_HDMI_AUDIO "$D/qemu-$V/hw/arm/raspi4b.c"; then
  patch -d "$D/qemu-$V" -p1 < "$RPX_ROOT/patches/qemu-pi4-audio.patch"
fi
if ! grep -q rpx_gt_scale "$D/qemu-$V/hw/intc/bcm2836_control.c"; then
  patch -d "$D/qemu-$V" -p1 < "$RPX_ROOT/patches/qemu-pi4-timebase.patch"
fi
if [ ! -f "$D/qemu-$V/hw/arm/rpx_hvs_planes.h" ]; then
  patch -d "$D/qemu-$V" -p1 < "$RPX_ROOT/patches/qemu-pi4-film.patch"
fi
if [ ! -f "$D/qemu-$V/hw/misc/bcm2711_hevc.c" ]; then
  patch -d "$D/qemu-$V" -p1 < "$RPX_ROOT/patches/qemu-pi4-hevc.patch"
fi
if ! grep -q RPX_HVS_SCREEN "$D/qemu-$V/hw/arm/raspi4b.c"; then
  patch -d "$D/qemu-$V" -p1 < "$RPX_ROOT/patches/qemu-pi4-screen.patch"
fi
"$RPX_ROOT/tools/hevc/build.sh"
mkdir -p "$D/build"; cd "$D/build"
# --disable-pvg: apple-gfx does not build with the macOS 27 SDK (PGTask_t is obsoleted), and raspi4b has no use for it
[ -f build.ninja ] || ../qemu-$V/configure --target-list=aarch64-softmmu --enable-hvf --disable-docs --disable-werror --disable-pvg
ninja qemu-system-aarch64
codesign -d --entitlements - qemu-system-aarch64 2>&1 | grep -q com.apple.security.hypervisor || echo "warning: no hypervisor entitlement: HVF=1 will fail"
echo "built $D/build/qemu-system-aarch64"
