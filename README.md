# rpi-xnu: XNU and tvOS on Raspberry Pi 4

Research port of Apple's XNU kernel, and later the tvOS userland and UI, to the Raspberry Pi 4
(BCM2711). Development runs on QEMU's `raspi4b` machine. Built on
[tansanrao/xnu-on-pi](https://github.com/tansanrao/xnu-on-pi). See [docs/PLAN.md](docs/PLAN.md)
for the research, the findings and the phased plan.

## Status
- **Kernel.** XNU (xnu-12377, `DEVELOPMENT ARM64 BCM2711`) builds with Xcode 27.2 and boots in
  QEMU raspi4b with 4 CPUs, GIC, PL011, IOKit, BSD, networking (AF_UNIX) and a framebuffer console.
- **Darwin console root.** The source-built Darwin runtime and zsh reach a `darwin#` prompt, from
  a RAM disk or from the SD card (`rd=sd0`). `console-test.py` passes.
- **tvOS 26.4 (Apple TV HD, AppleTV5,3) user space**, booting from a 16 GiB HFS+ SD image:
  - Apple's `/sbin/launchd`, dyld and the 2.4 GB shared cache run on our kernel.
  - Every launchd boot task completes: mount, data protection, FIPS POST, keybag,
    usermanagerd and the job-cache loader.
  - Daemons start next.
  - Kernel stand-ins come from [HakiOS](https://github.com/oosexgang/hakios-xnu-kernel):
    AMFI/Sandbox, IOSurface, IOMobileFramebuffer, AppleKeyStore and others.
  - The device identity is copied from the IPSW's own device tree.
  - See [docs/TVOS-BRINGUP.md](docs/TVOS-BRINGUP.md) for each blocker and its fix.
- **tvOS UI.** backboardd's window server draws through CoreAnimation's software renderer into
  the Pi's framebuffer. PineBoard starts HeadBoard, and the **tvOS Home screen** comes up about 4
  minutes after power-on under QEMU (TCG), with the Top Shelf and the app row:

  ![tvOS Home screen on QEMU raspi4b](docs/tvos-home-topshelf.png)

  - **Input.** Keys typed on the serial port become HID keyboard events in backboardd (kernel
    `/dev/tvpi-keys`, libtvpi): arrows move the focus, Return selects, Escape is Menu, `h` is Home.
    `scripts/tv-key.sh right select` or `nc -U build/qemu/serial.sock` while QEMU runs. On a real Pi 4 a USB
    keyboard plugged in next to the boot stick works the same way (`scripts/test-usb-keyboard.sh`). Settings opens and
    navigates:

    ![tvOS Settings on QEMU raspi4b](docs/tvos-settings.png)
  - Setup is skipped (`ForceNoBuddy`); with keys it could now be run (`SETUP=1`), but that is untested.
  - No daemon crashes during boot anymore: lsd's nil-persona abort is patched in libtvpi.
  - **Performance.** The idle Home screen used all four CPUs on daemons with nothing to do (iMessage, Siri,
    HomeKit, and a Bluetooth audio plugin looking up a missing service 220 times a second); now about 45%. Boot to
    the Home screen app is about 190 s (was 240 s) under QEMU's instruction translation (TCG), where navigation is
    2-3 frames a second (docs/TVOS-BRINGUP.md, section 17).
  - **60 frames a second with HVF.** `HVF=1` runs the guest's processors on the Mac's own cores
    (Hypervisor.framework), with a QEMU built by `scripts/build-qemu.sh` whose SD controller offers DMA: the Home
    screen app is up 94 s after QEMU starts, moving the focus runs at 57-60 frames a second, and a key reaches the
    screen in about 175 ms (section 18).
  - **Networking** under QEMU (`NET=1 scripts/boot-tvos.sh`): a virtio-net card in a slot the patched QEMU adds,
    `en0` in the kernel (`bsd/dev/arm/tvpi_vnet.c`), and configd told about it, so DNS, NTP and HTTPS to Apple work
    (section 19).
  - **All 11 Home screen apps** of the 23L243 IPSW (TV, Arcade, Photos, FaceTime, Music, Fitness, App Store,
    Podcasts, Search, Computers, Settings), up from 2. LaunchServices had registered only the 7 apps that need no data
    container (section 23). Settings, Photos, Fitness (both at their Apple Account sign-in) and Computers open. The
    store apps (TV, Arcade, Music, App Store) launch and wait for ever on FairPlay, which has no hardware here.
    FaceTime closes itself: it needs a nearby iPhone as its camera.

    ![tvOS Home screen with its 11 apps](docs/tvos-home-apps.png)
  - **Apps of our own**, built with the Xcode tvOS SDK, ad-hoc signed, and put on the Home screen by the same scripts
    that prepare the root (see [Our apps](#our-apps) and section 24).
  - **Real Pi 4 boot drive**: `scripts/make-pi4-usb.sh /Volumes/NAME` writes the firmware, a console loader and a
    tvOS-from-SD loader onto a FAT32 stick, with CPU 0 variants for both. A 4 GB Pi 4B booted the four-core RAM-disk
    console to `darwin#`, and **booted tvOS to the Home screen** from the USB-only image, which puts the firmware and
    tvOS on one USB 3 stick; keys go in over a serial cable. See
    [section 22](docs/TVOS-BRINGUP.md#22-a-real-raspberry-pi-4).
  - Setup (`SETUP=1`) stops at its black Hello screen waiting for a Bluetooth remote (section 20).
  - Earlier milestones: the boot logo (`docs/tvos-bootlogo.png`) and PreBoard's Recovery Mode
    (`docs/tvos-preboard-recovery.png`).

## Our apps

UIKit apps in `userland/`, listed in `userland/apps.sh`. `make-tvos-sd.sh`, `update-tvos-sd.sh` and the USB root build
and install all of them; `TVOS_APPS="hello debug"` picks some, `TVOS_APPS=` none. `scripts/install-apps.sh IMAGE`
puts just the apps into an image that exists. The screenshots are from QEMU with `HVF`; Jellyfin
and Files have not run on a real Pi yet.

![The Home screen with Debug, Files, Hello, Jellyfin and YouTube Web in front of Apple's apps](docs/tvos-apps-home.png)

**Debug** ([`userland/debug`](userland/debug/README.md), DebugTV): system, sensors (SoC temperature, clock, throttling), buttons, screen patterns
and a frame-rate test, processors and memory, network, sound, video decoders and WebKit, game controllers. The board's
sensors need the kernel's `kern.tvpi_board` sysctl; the values here are QEMU's.

![Debug: sensors](docs/tvos-debug-sensors.png)
![Debug: the button test](docs/tvos-debug-buttons.png)

**YouTube Web** ([`userland/youtube`](userland/youtube/README.md), TubeTV): `youtube.com/tv` in a full-screen WebKit view, driven by the remote's
keys. Browsing works, but **most videos don't play**: 4 of the 5 tried said "This video format is not supported".
tvOS's WebKit is built without Media Source, so YouTube can only send a plain 640x360 MP4, and has one for few videos.
Menu is Back; press it three times quickly to leave.

![YouTube Web playing Big Buck Bunny (Blender Foundation, CC BY 3.0)](docs/tvos-tubetv.png)

**Jellyfin** ([`userland/jellyfin`](userland/jellyfin/README.md), JellyTV): a client for Jellyfin servers, which are added and
changed in the app. Sign in with a name and password or with Quick Connect; then continue watching, next up, libraries, search, resuming, sound tracks and subtitles, and the server
hears what was watched. H.264 up to the height in Settings (480p at first) plays as it is; the server converts anything
else.

![Jellyfin: the start page](docs/tvos-jellyfin-home.png)
![Jellyfin: a film](docs/tvos-jellyfin-film.png)

**Files** ([`userland/files`](userland/files/README.md), FilesTV): the files on SMB servers (Windows, Samba, a NAS), found by Bonjour or added in the app,
with [libsmb2](https://github.com/sahlberg/libsmb2) (LGPL 2.1; the build downloads it). It shows pictures, text and PDFs
and plays MP4/MOV with H.264. It only reads.

![Files: a share](docs/tvos-files.png)

Both: tvOS here has no decoder for HEVC, VP9 or AV1, and the port has no sound output yet, so films are silent and
music doesn't play. Letters go in on a keyboard on the screen. `userland/local.sh` (not in git) can name your servers for
the build: `FILES_SERVER=smb://nas` and `JELLYFIN_SERVER=nas:8096`.

**Hello** ([`userland/hello`](userland/hello/README.md), HelloTV): "Hello, world" and a button. The one to copy for a new app.

![HelloTV running](docs/tvos-hello-app.png)

## Layout
```
docs/PLAN.md        research notes and implementation plan
scripts/env.sh      shared environment (paths, SDK, KDK, tool overrides)
scripts/build-all.sh            full build: kernel, runtime, console root, loader
scripts/build-kernel.sh         XNU build/link (BOARD=BCM2711)
scripts/build-kernel-archives.sh libpthread/HFS kernel archives built with XNU's own flags
scripts/qemu-run.sh             headless QEMU boot, wait for a serial marker, screendump
scripts/make-tvos-sd.sh         tvOS SD image: format, copy, first-boot files, job trim, ownership
scripts/prepare-tvos-root.sh    first-boot files (persona.kb, migration plist, watchdog prefs)
scripts/install-apps.sh         our apps alone, into a mounted root or an image
scripts/mount-tvos.sh           attach + mount build/sd/tvos.img on macOS (to inspect/edit)
scripts/boot-tvos.sh            build the loader for an SD root and boot tvOS in QEMU
scripts/tv-key.sh               press keys on the running tvOS (through build/qemu/serial.sock)
userland/apps.sh    the list of our tvOS apps, and how they are built and installed
tools/hfs-chown.py              rewrite file owners inside an HFS+ image offline (no sudo)
tools/trim-jobs.py              drop launchd jobs for hardware we don't have
tools/mkidentity-tv.py          device identity for the loader, from the IPSW DeviceTree
docs/TVOS-BRINGUP.md            tvOS bring-up notebook: every blocker and its fix
src/xnu-on-pi/      submodule: arkits/xnu-on-pi branch rpi4-tvos (our loader changes);
                    its xnu submodule is arkits/xnu branch rpi4-tvos (see Repositories)
src/twilight-xnu/   reference: tvOS on Mi Box (read-only, not a submodule)
deps/               KDK 26.5, Swift snapshot toolchain, tvOS IPSW (not in git; Apple
                    binaries stay local and are not redistributed)
```

## Prerequisites
- macOS with Xcode 27.x, plus Command Line Tools providing `MacOSX26.5.sdk`.
- `brew install qemu lld llvm blacktop/tap/ipsw`
- `deps/KDK_26.5_25F71.kdk`: Apple's KDK 26.5 (25F71), unpacked from the signed package
  (`pkgutil --expand-full`; no install or sudo needed).
- `deps/swift-toolchain`: swift.org `DEVELOPMENT-SNAPSHOT-2026-08-30-a`, unpacked from its
  notarized package. Needed for the Embedded Swift loader.
- This repository with its submodules, at **full history** (no `--depth`: the source-lock check verifies tag
  ancestry). `src/xnu-on-pi` is a submodule, and it brings the kernel and the rest of the sources as its own:
  ```sh
  git clone --recurse-submodules https://github.com/arkits/rpi-xnu-tvos.git rpi-xnu
  # or, in a checkout made without it:
  git submodule update --init --recursive
  ```
  The submodules are left on a detached commit. Before committing in one, check out its branch
  (`git -C src/xnu-on-pi checkout rpi4-tvos`, the same in `src/xnu-on-pi/xnu`).

## Repositories

| Repository | Branch | What it is |
| --- | --- | --- |
| [arkits/rpi-xnu-tvos](https://github.com/arkits/rpi-xnu-tvos) | `main` | this one: scripts, tools, libtvpi, our apps, docs |
| [arkits/xnu-on-pi](https://github.com/arkits/xnu-on-pi/tree/rpi4-tvos) | `rpi4-tvos` | submodule `src/xnu-on-pi`: the build superproject and the Embedded Swift loader, with our changes |
| [arkits/xnu](https://github.com/arkits/xnu/tree/rpi4-tvos) | `rpi4-tvos` | submodule `src/xnu-on-pi/xnu`: the kernel, with the BCM2711, tvOS and QEMU work |

They are forks of [tansanrao/xnu-on-pi](https://github.com/tansanrao/xnu-on-pi) and
[tansanrao/xnu](https://github.com/tansanrao/xnu), which the other submodules of xnu-on-pi also come from (Libc,
dyld, launchd and the rest, many of them on tansanrao's `xnu-on-pi` branches).

Read for reference, not needed to build (clone them into `src/` if you want them next to the rest):
- [oosexgang/hakios-xnu-kernel](https://github.com/oosexgang/hakios-xnu-kernel): HakiOS, where the kernel
  stand-ins (AMFI, Sandbox, IOSurface and others) come from.
- [dvg987/twilight-xnu](https://github.com/dvg987/twilight-xnu) and
  [dvg987/xnu-kernel-twilight](https://github.com/dvg987/xnu-kernel-twilight): tvOS on a Mi Box.

## Build and run
```sh
scripts/build-all.sh
scripts/qemu-run.sh "darwin#" 300          # build/qemu/serial.log + screen.png
make -C src/xnu-on-pi/loader run           # interactive serial console
```

### tvOS
```sh
ipsw download ipsw --device AppleTV5,3 --build 23L243        # into deps/ipsw
ipsw fw aea <system>.dmg.aea                                 # decrypt the system volume
hdiutil attach -nobrowse -readonly -noverify -owners on \
  -mountpoint deps/ipsw/extracted/mnt <system>.dmg
ipsw img4 im4p extract Firmware/all_flash/DeviceTree.j42dap.im4p -o deps/ipsw/extracted/dt/dt.bin
scripts/make-tvos-sd.sh                                      # build/sd/tvos.img (~10 GB used)
scripts/boot-tvos.sh "Debugger message" 900                  # build/qemu/serial.log + screen.png
scripts/update-tvos-sd.sh                                    # re-apply our files to an existing image
scripts/tv-key.sh right select menu                          # keys for the running tvOS (serial port)
scripts/build-qemu.sh                                        # QEMU with SD DMA and a virtio slot
#   networking: add  -netdev user,id=n0 -device virtio-net-device,netdev=n0  to QEMU_EXTRA
HVF=1 QEMU_EXTRA="-vnc 127.0.0.1:0,password=on" scripts/boot-tvos.sh NEVER-MATCH 14400 &   # interactive, 60 fps
printf 'set_password vnc tvos\n' | nc -U build/qemu/m.sock      # then: open vnc://:tvos@127.0.0.1:5900
scripts/tv-remote.py                                         # type keys into it from a terminal
                                                             # (SETUP=1: run Setup instead of skipping it)
```
`HVF=1` needs an Apple silicon Mac; without it QEMU translates instructions (slow, but it works anywhere).
Use VNC, not `QEMU_DISPLAY=cocoa`: a QEMU with a window stalled early in boot at 0% CPU (likely macOS throttling it, App Nap).
Apple's binaries (IPSW, KDK, the SD image, `build/identity/identity.h`) stay on your machine.
