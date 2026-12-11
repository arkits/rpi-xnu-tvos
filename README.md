# rpi-xnu: XNU and tvOS on Raspberry Pi 4

Research port of Apple's XNU kernel, and later the tvOS userland and UI, to the Raspberry Pi 4
(BCM2711). Development runs on QEMU's `raspi4b` machine. Built on
[tansanrao/xnu-on-pi](https://github.com/tansanrao/xnu-on-pi). See [docs/PLAN.md](docs/PLAN.md)
for the research, the findings and the phased plan.

## Status
- XNU (xnu-12377.101.15, `DEVELOPMENT ARM64 BCM2711`) builds with Xcode 27.2 and boots in QEMU
  raspi4b with 4 CPUs, GIC, PL011, IOKit, BSD and an HFS+ RAM root.
- The source-built Darwin runtime and zsh reach a `darwin#` prompt. `console-test.py` passes.
- A firmware framebuffer feeds XNU's video console ([screenshot](docs/first-framebuffer.png)).
- tvOS 26.4 for Apple TV HD (AppleTV5,3) is verified to match our CPU and page size:
  plain arm64, ARMv8.0, 4 KiB code-sign pages, ad-hoc signed.
- Next: an SDHCI block driver so the 2.4 GB shared cache can live on disk, then AF_UNIX, Apple's
  launchd, the framebuffer/IOSurface services, and backboardd/PineBoard with CoreAnimation's
  software renderer.

## Layout
```
docs/PLAN.md        research notes and implementation plan
scripts/env.sh      shared environment (paths, SDK, KDK, tool overrides)
scripts/build-all.sh            full build: kernel, runtime, console root, loader
scripts/build-kernel.sh         XNU build/link (BOARD=BCM2711)
scripts/build-kernel-archives.sh libpthread/HFS kernel archives built with XNU's own flags
scripts/qemu-run.sh             headless QEMU boot, wait for a serial marker, screendump
src/xnu-on-pi/      upstream superproject (branch rpi4-tvos holds our loader changes);
                    its xnu submodule is on branch rpi4-tvos too
src/twilight-xnu/   reference: tvOS on Mi Box (read-only)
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
- `src/xnu-on-pi` cloned with submodules and **full history** (the source-lock check verifies
  tag ancestry).

## Build and run
```sh
scripts/build-all.sh
scripts/qemu-run.sh "darwin#" 300          # build/qemu/serial.log + screen.png
make -C src/xnu-on-pi/loader run           # interactive serial console
```
