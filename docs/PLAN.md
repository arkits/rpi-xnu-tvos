# Plan: tvOS on a Raspberry Pi 4

Where the port stands, what comes next, and the research it was built on. Status as of 24 December 2026.

The first goal was to boot Apple's XNU on a Raspberry Pi 4 (BCM2711, four Cortex-A72, VideoCore VI) and to get tvOS's own
interface on the screen. That works, on the real board, from one USB stick. The goal now is a Pi that is pleasant to use as a TV
box: a steady 60 frames a second, sound, text from a keyboard, and video.

## 1. Where it stands

| Phase | State | What there is |
|---|---|---|
| 0. Tools | done | Xcode 27.2, KDK 26.5, an Embedded Swift toolchain, our own QEMU build |
| 1. XNU boots | done | four CPUs, GIC, serial port, IOKit, BSD, a `darwin#` prompt, in QEMU and on the Pi |
| 2. tvOS's user space | done | Apple's launchd, dyld and shared cache; every boot task completes |
| 3. Display | done | an `IOMobileFramebuffer` and `IOSurface` of ours; 1080p, shown by the Pi's display controller without a copy |
| 4. tvOS's interface | done | PineBoard, the Home screen, Settings, input, all 11 apps of the IPSW listed, five apps of ours |
| 5. A real Pi 4 | done | boots from a USB 3 stick; USB keyboards and remotes, Ethernet |
| 6. The GPU | works, being made faster | a kernel driver for the V3D, Mesa, and tvOS's window server on OpenGL ES |
| 7. A usable TV box | in progress | sound and typing work in QEMU; video: section 2 |

Measured on a 4 GB Pi 4B on 23 and 24 December:

| | |
|---|---|
| From the kernel's start to the Home screen | about 30 s (four boots; the very first boot of a stick takes minutes) |
| Scrolling the Home screen | about 53 frames a second; 19-25 in the first two seconds |
| Moving in Settings | 23-36 frames a second; 2.3 s to open |
| A draw call | 92 microseconds on average, 194 before the fix to the L2 cache |

## 2. What comes next

**Now**

- **Sound over HDMI, on the Pi.** The driver, the plug-in for tvOS's audio server and the 24 MHz clock it needs work in QEMU
  (section 27 of the notebook). What a real TV makes of it is the next test.
- **HEVC on the Pi 4's decoder, on the Pi.** A kernel driver and a decoder plug-in for VideoToolbox play films in QEMU, with a
  model of the decoder (section 28 of the notebook). If the real one doesn't pass the plug-in's self-test, the processor decodes
  as before.
- **4K output, on the Pi.** Works in QEMU: tvOS draws 1080p, the display controller makes it larger, and films get all of the
  TV's pixels. It needs two lines in `config.txt` (section 25 of the notebook).
- **Typing with a USB keyboard, on the Pi.** Works in QEMU, in our apps.
- **A steady 60 frames a second.** What is left, by what it costs:
  - about five frames a second take 40-65 ms;
  - the GPU makes about 11 passes for a frame, and loading and storing tiles between them is half of its time;
  - a new texture takes about 6 ms, which is what makes Settings slow to open.

**After that**

- **Our apps on the real Pi.** Jellyfin, Files, YouTube Web and Debug have run in QEMU only.
- **H.264 on the Pi 4's decoder.** The processor decodes it now, with Apple's own decoder. How well a Pi keeps up with that is
  to be measured first.
- **Ethernet with interrupts.** The driver looks at the hardware every millisecond.

**Not planned, or not possible**

- **Metal.** OpenGL ES was the shorter way: Mesa has a driver for this GPU, while Metal needs a whole implementation with a
  shader compiler. Apps that insist on Metal don't draw.
- **The App Store and protected video.** They need FairPlay, which needs Apple's hardware.
- **Wi-Fi and Bluetooth.** Nobody has started on either. Setup is skipped, because it waits for a Bluetooth remote.
- **AES and SHA in hardware.** The Pi 4's processor lacks the instructions that Apple's code uses, so the kernel does their work
  in software. The loops that HTTPS, checksums and unpacking need are done whole, some 3 to 11 times faster than instruction by
  instruction.

## 3. How we test

QEMU's `raspi4b` machine runs everything first, with models of the Pi 4's USB controller, Ethernet, display controller and GPU that
this project added. Some things only the real board can show: whether the GPU draws the right pixels (QEMU's model draws
nothing), how fast anything is, and mistakes with the processor's caches (QEMU has none; `tools/cachecheck` looks for
those). So a claim here that says "on the Pi" was seen on a Pi.

## 4. What made it possible

1. **The Apple TV HD's tvOS, not the Apple TV 4K's.** Its A8 is ARMv8.0 like the Cortex-A72: plain `arm64`, no pointer
   authentication, no LSE atomics. It also uses 4 KiB pages, the size our kernel runs with. Apple TV HD still gets tvOS 26.
2. **The kernel and tvOS are of the same generation.** tvOS 26.4 is Darwin 25.4, the same xnu-12377 as Apple's published
   source, so system calls, Mach traps and MIG interfaces line up.
3. **The interface can be drawn without a GPU.** CoreAnimation has a renderer for the processor. It got the Home screen up long
   before there was a GPU driver, and it is still the fallback.
4. **Apple's closed kernel extensions can be stood in for.** HakiOS had written stand-ins for AMFI, the sandbox, IOSurface,
   IOMobileFramebuffer, the keystore and others for the same kernel release.
5. **CoreAnimation still has its OpenGL ES renderer.** The window server no longer asks for it, but it can be made to.

### Checked in the tvOS 26.4 (23L243) image for AppleTV5,3

- The system volume is 8.6 GB of APFS, decrypted with `ipsw fw aea` (the key comes from Apple's public key service). There are no cryptexes:
  the shared cache is on the system volume.
- `dyld_shared_cache_arm64` is plain arm64: 46 subcaches, 2,389 images, 2.4 GB on disk.
- Every binary looked at is `arm64` with a minimum of tvOS 26.4.
- No ARMv8.1 or later instructions in dyld, launchd, backboardd, libobjc, CoreFoundation, QuartzCore or libswiftCore: none
  in about 2.3 million. The scan did not look for the AES and SHA instructions, which are an optional part of ARMv8.0. tvOS uses them
  and the Pi lacks them, which stopped the first boot on the real board.
- Code signatures use 4 KiB pages. Apple's binaries are signed ad hoc and trusted through a list, so no certificates are needed.

## 5. Prior art

| Project | Hardware | User space | Interface |
|---|---|---|---|
| [tansanrao/xnu-on-pi](https://github.com/tansanrao/xnu-on-pi) | QEMU raspi4b, Pi 5 | Apple's open source, built from source | a serial console. **Our base** |
| [oosexgang/hakios-xnu-kernel](https://github.com/oosexgang/hakios-xnu-kernel) | Snapdragon phones, QEMU `virt` | iOS 26 and 27 | the iOS Home screen, also without a GPU. **Our kernel stand-ins and OpenGL ES layer** |
| [dvg987/twilight-xnu](https://github.com/dvg987/twilight-xnu) | Xiaomi Mi Box S (Amlogic S905X5M) | tvOS 16.5 | the tvOS Home screen, with Metal over Vulkan |
| Ken-u/MaliMetal | RK3588 | iPadOS 17 | Metal over Vulkan |

## 6. Build fixes for an Xcode 27.2 host

- No `availability.pl` in the public SDK: `bsd/sys/make_symbol_aliasing.sh` now honours
  `AVAILABILITY_PL_OVERRIDE`, pointing at `AvailabilityVersions/dst/usr/local/libexec/availability.pl`
  (built from the submodule). Commit on the `rpi4-tvos` branch of the xnu submodule.
- The XNU version can't be derived from the SDK/KDK pair: set `RC_DARWIN_KERNEL_VERSION=25.5.0`.
- `libfirehose_kernel.a` for the Cortex-A72 is built with xcodebuild, adding libplatform/private,
  EXPORT_HDRS libkern(+firehose) and osfmk search paths. The kernel build also needs
  `-I libdispatch/dst-a72/usr/local/include/kernel` for `os/firehose_buffer_private.h`.
- libpthread and HFS kernel archives are compiled with XNU's own `bsd/DEVELOPMENT/.CFLAGS`, minus
  the in-tree private defines (they are kexts in Apple's build, and libpthread's `kern_internal.h`
  reuses XNU's `_SYS_PTHREAD_INTERNAL_H_` include guard). `hfs_iokit.cpp` keeps the full in-kernel
  view, or IOKit's reserved vtable slots end up undefined.

## 7. Open questions

- What takes the GPU's passes per frame, and can CoreAnimation be talked out of some of them?
- Twice in QEMU the kernel stopped because time went backwards on a CPU by about a millisecond. It has never happened on a Pi.
- tvOS downloads and unpacks assets once it is online. With emulated encryption that keeps a core busy for minutes after the first boots.

Apple's binaries (the KDK and the IPSW) are used locally for research and never redistributed. Images built from them stay local too.
