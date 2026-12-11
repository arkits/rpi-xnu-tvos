# XNU + tvOS on Raspberry Pi 4: research notes and implementation plan

Status as of 2026-12-11. Goal: boot Apple's XNU on a Raspberry Pi 4 (BCM2711, 4x Cortex-A72,
VideoCore VI) and get the tvOS graphical shell (backboardd + PineBoard) on screen. QEMU's
`raspi4b` machine is the development target.

## 1. Prior art (what already exists)

| Project | Hardware | Kernel | Userland | UI |
|---|---|---|---|---|
| tansanrao/xnu-on-pi | QEMU raspi4b, real Pi 5 | xnu-12377.101.15 (macOS 26.4 cohort), `DEVELOPMENT ARM64 BCM2711/BCM2712`, 4K pages | Apple OSS built from source (dyld, Libc, libSystem, zsh, vim…) on a 16 MiB HFS+ RAM disk; custom PID 1 at `/sbin/launchd` | none: serial console only, no framebuffer, no network, no storage |
| dvg987/twilight-xnu | Xiaomi Mi Box S 3rd gen (Amlogic S905X5M, Cortex-A55, Mali GPU) | HakiOS XNU fork + box drivers | the user's own tvOS 16.5 OTA for AppleTV6,2 (A10X, arm64) | full tvOS UI (PineBoard), Metal via MaliMetal (Metal→Vulkan bridge on Mesa PanVK), hardware video decode |
| oosexgang/hakios-xnu-kernel | Snapdragon phones, QEMU `virt` | xnu-12377.121.6 | iOS 26/27 IPSW userland | SpringBoard home screen; **`gpu=0` uses CoreAnimation's software renderer**; reached the home screen in QEMU too |
| Ken-u/MaliMetal | RK3588 | UniXNU | iPadOS 17 | Metal API on Vulkan (PanVK) through a `darwin-drm` libdrm shim to an IOKit user client |

Our base is tansanrao's work, because it already targets the exact SoC (BCM2711) and QEMU machine.
twilight and HakiOS show which pieces Apple's GUI userland needs from a foreign kernel and board.

## 2. Key findings that shape the plan

1. **Use the Apple TV HD (AppleTV5,3, A8 "t7000") tvOS image, not the Apple TV 4K.**
   - The A8 is ARMv8.0 like the Cortex-A72 (no LSE atomics, no PAC, plain `arm64` rather than
     `arm64e`). A10X/A12 images may use v8.1+ instructions or arm64e.
   - A7 and A8 are Apple's 4K-page SoCs. The Cortex-A72 has **no 16K translation granule**, which is
     why tansanrao's kernel runs 4K pages. Userland built for A9 and later assumes 16K pages. To
     verify once the IPSW is unpacked: the shared-cache mapping alignment and the `vm_page_size`
     assumptions.
   - AppleTV5,3 still receives tvOS 26: 26.4 (23L243) through 26.6.1 (23L781, currently signed).
     **tvOS 26.4 is Darwin 25.4, the same xnu-12377.101 release as our kernel**, so the syscall,
     Mach-trap and MIG ABIs line up.
2. **A GPU driver isn't needed for the first UI.** CoreAnimation has a CPU renderer, and HakiOS used
   it to reach the iOS home screen (`gpu=0`), including under QEMU TCG. QEMU raspi4b emulates
   only the VideoCore mailbox framebuffer, so software rendering is the only option in QEMU anyway.
3. **The kernel needs replacements for Apple's closed kexts, not just board drivers.**
   - Display scan-out: an `IOMobileFramebuffer`-compatible service on top of the firmware
     framebuffer (mailbox property tags `0x48003/0x48004/0x48005/0x40001`).
   - `IOSurface`: a reimplementation, or an in-kernel subset.
   - HID: keyboard/remote input. QEMU raspi4b has no USB keyboard on DWC2 in practice, so use the
     UART or a virtual HID service first.
   - Stubs that userland probes: `AppleARMPE`-style properties, `IOAcceleratorES`, AppleKeyStore,
     SEP and NVRAM.
4. **Code signing and AMFI.** tansanrao's config builds `CONFIG_NO_AMFI` with no code-signing
   enforcement. Apple's tvOS binaries carry signatures and entitlements, and launchd's XPC
   services need them parsed. Plan: keep enforcement off, but provide the entitlement-query paths
   that launchd, xpcproxy and runningboardd call (`csops`, `CS_OPS_ENTITLEMENTS_BLOB`). HakiOS's
   AMFI stand-in is the model.
5. **Storage.** tvOS's system volume is several GB of APFS. Two complications:
   - The QEMU raspi4b SD controller (SDHCI/EMMC2) has no XNU driver yet.
   - XNU's APFS is a closed kext.
   Options: (a) repack the needed subset of the tvOS root into HFS+ (twilight and HakiOS both
   build their own images), or (b) a large RAM disk. Start with (b) under QEMU with `-m 2G`, which
   is the raspi4b limit, then write an SDHCI block driver.
6. **The host toolchain works without a full Apple-internal environment.** See §4. The KDK comes
   from Apple's signed package via the dortania mirror (checksum and Apple signature verified).

### Verified against the tvOS 26.4 (23L243) AppleTV5,3 IPSW (2026-12-11)
- System volume: `043-00671-281.dmg.aea`, decrypted with `ipsw fw aea` (key from Apple's public
  key service). 8.6 GB APFS, 7.5 GB used. Mounts natively on macOS. No cryptexes; the shared cache
  is on the system volume.
- `dyld_shared_cache_arm64`: plain arm64, 46 subcaches, 2389 images, 2 GB shared region at
  0x180000000.
- Every binary checked is `MH_MAGIC_64 ARM64 ALL` (no arm64e) with minos tvOS 26.4.
- **No ARMv8.1+ instructions** (LSE atomics, RDM, dot-product, LDAPR, PAC) in dyld, launchd,
  backboardd, libsystem_platform/pthread, libobjc, CoreFoundation, QuartzCore or libswiftCore:
  0 hits in about 2.3M instructions. The scanner was validated against a host arm64e binary.
- **Code-signature page size is 4 KiB**: launchd is 569,936 bytes with 133 code hashes. The userland
  targets a 4K-page kernel, the same as ours. Segments are 16K-aligned, which a 4K kernel also
  accepts.
- System binaries are **ad-hoc signed** (platform trust comes from the trust cache), so a
  `CONFIG_NO_AMFI` kernel needs no Apple certificate chain. Entitlements are embedded and readable.
- Present: `/Applications/PineBoard.app`, `/usr/libexec/backboardd`, `/sbin/launchd`, 384
  LaunchDaemons including `com.apple.Pineboard`, `backboardd`, `runningboardd`, `lsd`, `notifyd`,
  `cfprefsd`, `logd` and `mobilegestalt`.
- **New constraint:** the shared cache is about 2.4 GB on disk and QEMU raspi4b has 2 GiB of RAM, of
  which XNU currently uses about 0.9 GiB. The cache can't sit on a RAM disk, so a **block-device
  driver (EMMC2/SDHCI) moves to the start of Phase 2**, letting dyld page the cache in from the SD
  image on demand.

## 3. Phases

### Phase 0: environment (done)
- Xcode 27.2, CLT MacOSX26.5 SDK, KDK 26.5 (25F71), QEMU 11.1.4, lld/llvm-objcopy and the Swift
  DEVELOPMENT-SNAPSHOT-2026-08-30 toolchain (Embedded Swift, for the loader).
- Scripts: `scripts/env.sh`, `scripts/build-kernel.sh`, `scripts/build-kernel-archives.sh`.

### Phase 1: XNU boots on QEMU raspi4b (done for the kernel; userland in progress)
- [x] Build BCM2711 XNU with the Xcode 27.2 toolchain (fixes in §4).
- [x] The loader embeds the kernel and an HFS+ root. XNU starts all 4 CPUs, GIC, PL011, IOKit,
  BSD and MACF.
- [x] Build the source-built Darwin runtime and zsh console root, then boot to a `darwin#` prompt:
  `support/console-test.py --no-sockets` prints `console gate PASS`.

### Phase 2: tvOS userland foundation (headless)
0. SDHCI/EMMC2 block driver (IOBlockStorageDevice) so XNU can mount a large HFS+ volume from
   QEMU's `-drive if=sd`; the same controller is used on the real Pi 4. Also extend XNU's usable
   RAM past the VideoCore carve-out (currently only the first bank, about 0.9 GiB).
1. Unpack the AppleTV5,3 tvOS 26.4 IPSW. Extract the system volume (APFS) with `apfs-fuse` or
   `ipsw`. Check the shared cache: page alignment, architecture (`arm64` vs `arm64e`) and
   instruction-set level (scan for LSE/v8.1+ opcodes).
2. Build a root containing Apple's real `dyld`, `dyld_shared_cache_arm64`, `/usr/lib`,
   `/System/Library/Frameworks` and `PrivateFrameworks`, plus a minimal `/sbin/launchd`
   replacement (ours) that starts single binaries. First target: `/bin/sh`-equivalent tvOS
   binaries and simple daemons (`notifyd`, `cfprefsd`).
3. Kernel work, driven by what fails:
   - commpage fields the 26.4 libSystem expects
   - shared-region size and slide for the shared cache
   - `CONFIG_NO_AMFI` entitlement paths
   - `proc_info` and `sysctl` probes
   - `hw.model`/`hw.machine` reporting AppleTV5,3
   - device-tree `/product` properties that MobileGestalt reads
4. Turn networking (UNIX-domain sockets) back on: launchd/XPC needs AF_UNIX. tansanrao compiled
   sockets out.
5. Run Apple's launchd with a trimmed `LaunchDaemons` set (twilight's job list:
   `notifyd`, `cfprefsd`, `logd`, `runningboardd`, `backboardd`, `lsd`, `PineBoard`…).

### Phase 3: display path
0. [x] The loader gets a 1280x720x32 framebuffer from the VideoCore firmware (mailbox channel 8,
   `loader/Framebuffer.c`) and passes it in `boot_args.Video`. XNU's text video console draws on
   it (QEMU `screendump`: `scripts/qemu-run.sh`). The console gate still passes.
1. A kernel `BCM2711Framebuffer` IOService that allocates the firmware framebuffer through the
   mailbox, publishes it to the device tree and serves an `IOMobileFramebuffer`-compatible user
   client (swap-begin/swap-submit/swap-end, display size, vsync events through a timer).
2. A minimal `IOSurface` implementation (create/lookup/lock with shared memory) and an
   `IOAcceleratorES` stub, so QuartzCore picks its software renderer.
3. Test client: a small tvOS-SDK program that uses CoreAnimation to draw a layer tree, before
   backboardd itself.

### Phase 4: tvOS UI
1. backboardd up with the software renderer and our framebuffer, showing a solid frame.
2. PineBoard (the tvOS home screen): satisfy its daemons (`runningboardd`, `lsd`,
   `containermanagerd`, `mobilegestalt`, `usermanagerd`…) as twilight does.
3. Input: a HID event-system service fed from UART keystrokes (arrow keys, select, menu) emulating
   the Siri remote; later USB HID on real hardware.

### Phase 5: real Pi 4 hardware
- SD-card image (firmware `start4.elf` + `config.txt` + our loader), plus the EMMC2 SDHCI driver.
- Firmware framebuffer over HDMI, which works the same way on hardware.
- Optional: GPU acceleration via Mesa **v3dv** (Vulkan for VideoCore VI) plus a MaliMetal-style
  Metal→Vulkan bridge and a V3D IOKit user client. This is a project in itself.

## 4. Build fixes found so far (Xcode 27.2 host)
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

## 5. Risks and open questions
- Page size: if tvOS 26 for A8 assumes 16K anywhere, Pi 4 can't satisfy it. The Pi 5 (A76) can.
- Performance: QEMU TCG is slow. HakiOS reports hours for the first software Metal frame.
  CoreAnimation's CPU renderer should be far cheaper, but expect minutes per boot.
- QEMU raspi4b memory is fixed at 2 GiB. A tvOS userland plus a RAM-disk root must fit.
- Apple's userland expects SEP, keybag and FairPlay services. Stub or disable them, and accept that
  protected content and App Store sign-in won't work (twilight has the same limits).
- Legal: Apple binaries (KDK, IPSW) are used locally for research and are never redistributed.
  Images built from them must stay local.
