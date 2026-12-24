# Get started

How to build the kernel, the loader and a tvOS disk image on a Mac, and boot them in QEMU or on a real Raspberry Pi 4.

## Prerequisites

- A Mac with Xcode 27.x, and Command Line Tools that have `MacOSX26.5.sdk`. QEMU runs at full speed only on Apple silicon.
- `brew install qemu lld llvm blacktop/tap/ipsw`
- `deps/KDK_26.5_25F71.kdk`: Apple's Kernel Debug Kit 26.5 (25F71), unpacked from its signed package with
  `pkgutil --expand-full`. It needs no installing and no sudo.
- `deps/swift-toolchain`: swift.org's `DEVELOPMENT-SNAPSHOT-2026-08-30-a`, unpacked from its notarized package. The loader is
  written in Embedded Swift.
- This repository with its submodules, at **full history** (no `--depth`: a check of the sources looks at the tags'
  ancestry):

  ```sh
  git clone --recurse-submodules https://github.com/arkits/rpi-xnu-tvos.git rpi-xnu
  # or, in a checkout made without them:
  git submodule update --init --recursive
  ```

  Submodules are left on a detached commit. Before committing in one, check out its branch
  (`git -C src/xnu-on-pi checkout rpi4-tvos`, and the same in `src/xnu-on-pi/xnu`).

`deps/` and `build/` are not in git. Apple's files (the KDK, the IPSW, the images, `build/identity/identity.h`) stay on
your machine.

## Build and run

Start with the console: XNU and a small Darwin system built from source, ending at a `darwin#` prompt. It needs nothing from
tvOS.

```sh
scripts/build-all.sh                       # kernel, runtime, console root, loader
scripts/qemu-run.sh "darwin#" 300          # boots it; build/qemu/serial.log and screen.png
make -C src/xnu-on-pi/loader run           # the same, with the console in your terminal
```

## tvOS in QEMU

Get tvOS 26.4 (23L243) for the Apple TV HD and unpack its system volume and device tree:

```sh
ipsw download ipsw --device AppleTV5,3 --build 23L243        # into deps/ipsw
ipsw fw aea <system>.dmg.aea                                 # decrypts the system volume
hdiutil attach -nobrowse -readonly -noverify -owners on \
  -mountpoint deps/ipsw/extracted/mnt <system>.dmg
ipsw img4 im4p extract Firmware/all_flash/DeviceTree.j42dap.im4p -o deps/ipsw/extracted/dt/dt.bin
```

Then make the disk image and boot it:

```sh
scripts/make-tvos-sd.sh                    # build/sd/tvos.img: 16 GiB, about 10 used
scripts/build-qemu.sh                      # QEMU 11.1.4 with our patches
HVF=1 QEMU_EXTRA="-vnc 127.0.0.1:0,password=on" scripts/boot-tvos.sh NEVER-MATCH 14400 &
printf 'set_password vnc tvos\n' | nc -U build/qemu/m.sock
open vnc://:tvos@127.0.0.1:5900
```

The Home screen is up about a minute and a half later. `HVF=1` runs the guest on the Mac's own cores and needs Apple silicon;
without it QEMU translates every instruction, which works anywhere but takes minutes to boot and draws 2-3 frames a second.
Use VNC and not `QEMU_DISPLAY=cocoa`: a QEMU with a window stalled early in the boot.

Useful afterwards:

| | |
|---|---|
| `scripts/tv-key.sh right select menu` | presses keys on the running tvOS |
| `scripts/tv-remote.py` | sends what you type in a terminal: arrows, Return, Escape for Menu, `h` for Home |
| `NET=1 scripts/boot-tvos.sh` | with a network |
| `scripts/update-tvos-sd.sh` | puts our current files into an image that exists |
| `scripts/mount-tvos.sh` | mounts the image on the Mac |

## A real Pi 4

You need a Pi 4B (tested with 4 GB), a 5.1 V, 3 A supply, a screen on HDMI 0 (the port beside USB-C), and a USB 3 stick of 32 GB
or more in a blue port. The microSD slot stays empty. The stick has to be a plain flash drive: USB-attached SCSI (UAS) and
hubs don't work for it.

**1. The boot partition.** A 256 MiB image with one FAT32 partition, filled with the Pi's firmware and our loaders:

```sh
mkdir -p build/pi4-release && cd build/pi4-release
mkfile -n 256m pi4-usb-boot.img
python3 -c 'import struct
f = open("pi4-usb-boot.img", "r+b"); f.seek(446)
f.write(struct.pack("<B3sB3sII", 0, b"\xfe\xff\xff", 12, b"\xfe\xff\xff", 2048, 522240)); f.seek(510); f.write(b"\x55\xaa")'
disk=$(hdiutil attach -nomount -imagekey diskimage-class=CRawDiskImage pi4-usb-boot.img | awk 'NR==1{print $1}')
newfs_msdos -F 32 -v RPIBOOT "${disk/disk/rdisk}s1" && diskutil mount "${disk}s1"
cd ../.. && scripts/make-pi4-usb.sh /Volumes/RPIBOOT
hdiutil detach "$disk"
```

**2. The whole stick.** tvOS from the image above, the loader that starts it from USB, and the GPU's part:

```sh
cp -c build/sd/tvos.img build/pi4-release/pi4-tvos-root.img
USB_BOOTARGS="exec_env=backboardd:TVPI_GL=1" scripts/build-usb-root.sh    # build/usb-only/pi4-tvos-usb.img
scripts/build-mesa.sh
scripts/install-gl.sh build/usb-only/pi4-tvos-usb.img
```

**3. Write it.** This erases the stick, so check the disk's number twice:

```sh
diskutil list external
diskutil unmountDisk /dev/diskN
sudo dd if=build/usb-only/pi4-tvos-usb.img of=/dev/rdiskN bs=4m
diskutil eject /dev/diskN
```

**4. Boot.** The kernel's log scrolls by, then the Apple logo, then the Home screen. The first boot takes some minutes longer,
because tvOS looks at all its apps. A USB keyboard or a 2.4 GHz remote works in any other port: arrows, Return, Escape
for Menu, Home. A Pi that never tries USB needs a newer bootloader (Raspberry Pi Imager, Misc utility images).

Things to know:

- **Before cutting the power**, wait for `everything is on the stick` on the serial console. Writes wait in memory
  for up to three minutes; pulling the plug early loses the newest ones.
- **A serial console** helps when something goes wrong: a 3.3 V USB adapter on pins 6 (ground), 8 and 10, at 115200 8N1.
  `tools/serial-log.py` records it, and `scripts/tv-key.sh` sends keys through it.
- **Updating a stick** doesn't need a new image. With the stick in the Mac, `scripts/install-gl.sh /Volumes/tvOS` and
  `scripts/install-apps.sh /Volumes/tvOS` bring the libraries and the apps up to date. For a new kernel, run
  `scripts/build-usb-root.sh --boot-only` with the same `USB_BOOTARGS`, and copy `loader-usb.img` from
  `build/usb-only/boot-partition.img` to `RPIBOOT`. A stick made before 24 December also needs the line
  `hdmi_drive=2` in its `config.txt`, under `[pi4]`, for sound.

More in [section 22 of the notebook](TVOS-BRINGUP.md#22-a-real-raspberry-pi-4).

## Our apps

[`userland/apps.sh`](../userland/apps.sh) lists them; the image scripts build and install all of them.
`TVOS_APPS="hello debug"` picks some and `TVOS_APPS=` none. `scripts/install-apps.sh IMAGE` puts just the apps into an image that exists.

To make one, copy [`userland/hello`](../userland/hello/README.md) and add it to the list. [`userland/common`](../userland/common/README.md)
has the build and shared code. `userland/local.sh`, which git ignores, can name your servers for the build:
`FILES_SERVER=smb://nas` and `JELLYFIN_SERVER=nas:8096`.

## Repositories

| Repository | Branch | What it is |
| --- | --- | --- |
| [arkits/rpi-xnu-tvos](https://github.com/arkits/rpi-xnu-tvos) | `main` | this one: scripts, tools, what runs in tvOS, docs |
| [arkits/xnu-on-pi](https://github.com/arkits/xnu-on-pi/tree/rpi4-tvos) | `rpi4-tvos` | submodule `src/xnu-on-pi`: the build and the Embedded Swift loader |
| [arkits/xnu](https://github.com/arkits/xnu/tree/rpi4-tvos) | `rpi4-tvos` | submodule `src/xnu-on-pi/xnu`: the kernel, with the drivers for the Pi 4 |

The last two are forks of [tansanrao/xnu-on-pi](https://github.com/tansanrao/xnu-on-pi) and
[tansanrao/xnu](https://github.com/tansanrao/xnu). The other submodules of xnu-on-pi (Libc, dyld, launchd and the rest) are
tansanrao's too.

Good to read, not needed to build: [HakiOS](https://github.com/oosexgang/hakios-xnu-kernel),
[twilight-xnu](https://github.com/dvg987/twilight-xnu) and its
[kernel](https://github.com/dvg987/xnu-kernel-twilight).

## Layout

| Path | |
|---|---|
| `scripts/build-*.sh` | the kernel, the console system, QEMU, Mesa, the USB image |
| `scripts/make-tvos-sd.sh`, `update-tvos-sd.sh`, `install-*.sh` | make a tvOS image, and change one |
| `scripts/boot-tvos.sh`, `qemu-run.sh`, `tv-key.sh`, `tv-remote.py` | run it, and press keys |
| `scripts/test-*.sh` | tests in QEMU: USB, Ethernet, the GPU's driver, the window server, Settings |
| `patches/` | our changes to QEMU, among them models of the Pi 4's GPU, display controller and Ethernet |
| `tools/` | helpers for the Mac: image owners, launchd jobs, the serial log, checkers for caches and crypto |
| `userland/` | what runs inside tvOS: our apps, `libtvpi`, and OpenGL ES (`eagl`, `mesa`) |
| `docs/` | this guide, the plan and the notebook |
| `site/` | the website; `python3 site/build.py` makes it from these documents |
| `src/xnu-on-pi/` | the submodule with the loader and the kernel |
| `deps/`, `build/` | what you download, and what the scripts make (not in git) |
