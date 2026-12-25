# rpi-xnu: tvOS on a Raspberry Pi 4

A research port of Apple's XNU kernel and the tvOS 26.4 user space to the Raspberry Pi 4 (BCM2711). It boots from one
USB stick to the Home screen, drawn by the Pi's own GPU, and it also runs in QEMU on a Mac.

![The tvOS Home screen with five apps of ours in front of Apple's](docs/tvos-apps-home.png)

**[Website](https://arkits.github.io/rpi-xnu-tvos/)** ·
**[Get started](docs/GETTING-STARTED.md)** ·
**[Plan](docs/PLAN.md)** ·
**[Bring-up notebook](docs/TVOS-BRINGUP.md)**

## Status

As of 24 December 2026, on a 4 GB Pi 4B and in QEMU's `raspi4b` machine:

| | Real Pi 4 | QEMU | |
|---|---|---|---|
| Boot to the Home screen | ✅ about 30 s after the kernel starts | ✅ 94 s with HVF | firmware, loader and tvOS on [one USB 3 stick](docs/TVOS-BRINGUP.md#22-a-real-raspberry-pi-4) |
| Graphics | ✅ OpenGL ES on the V3D, 1080p | ✅ on the processor | [our kernel driver and Mesa](docs/TVOS-BRINGUP.md#25-the-pi-4s-gpu); no Metal |
| Speed | 🟡 Home about 53 fps, Settings 23-36 | ✅ 57-60 fps with HVF | the goal is a steady 60 |
| Input | ✅ USB keyboard, 2.4 GHz remote, serial | ✅ serial, USB keyboard | [as a remote](docs/TVOS-BRINGUP.md#15-input-the-serial-console-as-a-keyboard), and for [typing](docs/TVOS-BRINGUP.md#a-usb-keyboard) in our apps (typing: only tested in QEMU) |
| Ethernet | ✅ gigabit, DHCP | ✅ | [GENET driver](docs/TVOS-BRINGUP.md#26-ethernet-genet-on-the-pi-4) |
| Apple's apps | 🟡 Settings opens | 🟡 Settings, Photos, Fitness and Computers open | [the store apps](docs/TVOS-BRINGUP.md#23-the-home-screen-apps) wait for FairPlay |
| Our apps | not tested yet, except Hello | ✅ | [below](#our-apps) |
| Video | 🟡 HEVC up to 4K on its own decoder; H.264 not measured yet | 🟡 H.264 and HEVC up to 4K; HEVC on a model of the [Pi 4's own decoder](docs/TVOS-BRINGUP.md#28-hevc-on-the-pi-4s-decoder), H.264 on the processor | [shown by the display controller](docs/TVOS-BRINGUP.md#films-shown-by-the-hvs); [4K output](docs/TVOS-BRINGUP.md#4k-output) works in QEMU |
| Sound | ✅ | ✅ | [over HDMI](docs/TVOS-BRINGUP.md#27-sound-over-hdmi), 48 kHz stereo |
| Wi-Fi, Bluetooth, App Store | ❌ | ❌ | |

## Our apps

UIKit apps, built with Xcode's tvOS SDK and put on the Home screen by the same scripts that prepare the disk. Each has a
README with screenshots.

| App | |
|---|---|
| [Jellyfin](userland/jellyfin/README.md) | films, series and music from a Jellyfin server |
| [Files](userland/files/README.md) | pictures, text, PDFs and video on SMB servers |
| [YouTube Web](userland/youtube/README.md) | `youtube.com/tv` in WebKit; videos play in 720p (in QEMU; the version with that isn't on a real Pi yet) |
| [Debug](userland/debug/README.md) | sensors, buttons, screen tests, network, decoders |
| [Hello](userland/hello/README.md) | the smallest app: copy it to make your own |

## Build it

You need a Mac with Xcode 27, some 60-100 GB of free disk, and your own copies of Apple's KDK and the tvOS IPSW. The
[guide](docs/GETTING-STARTED.md) has the setup; after that:

```sh
git clone --recurse-submodules https://github.com/arkits/rpi-xnu-tvos.git rpi-xnu && cd rpi-xnu
scripts/build-all.sh           # the kernel, the console system and the loader
scripts/make-tvos-sd.sh        # a tvOS disk image, from the IPSW
scripts/build-qemu.sh          # QEMU with the devices tvOS needs
HVF=1 scripts/boot-tvos.sh     # tvOS in QEMU
```

For real hardware, see [A real Pi 4](docs/GETTING-STARTED.md#a-real-pi-4).

## Documentation

- [Get started](docs/GETTING-STARTED.md): prerequisites, building, QEMU, the USB stick, and what is where in this repository.
- [Plan](docs/PLAN.md): what is done, what comes next, and the research behind it.
- [Bring-up notebook](docs/TVOS-BRINGUP.md): every blocker and its fix, in the order they came up.
- A README in each folder of `userland/`, such as [libtvpi](userland/libtvpi/README.md) (the fixes inside Apple's
  programs), [eagl](userland/eagl/README.md) and [mesa](userland/mesa/README.md) (the GPU).

## Credits

Built on [tansanrao/xnu-on-pi](https://github.com/tansanrao/xnu-on-pi). The kernel's stand-ins for Apple's closed drivers,
and the OpenGL ES layer, come from [HakiOS](https://github.com/oosexgang/hakios-xnu-kernel).
[twilight-xnu](https://github.com/dvg987/twilight-xnu), tvOS on a Mi Box, showed what the user space needs.

This is an independent project, not affiliated with Apple. No Apple binaries are in this repository: you supply your own, and
the images you build from them must stay with you.
