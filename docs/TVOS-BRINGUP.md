# tvOS bring-up on the Raspberry Pi 4: lab notebook

What it takes to run Apple's tvOS 26.4 (23L243, AppleTV5,3 "J42dAP") userland on our XNU for the
Raspberry Pi 4, in the order the problems showed up: first in QEMU's `raspi4b` machine (sections 1-21), then on
the real board (from section 22). Each section says what was true when it was written; the [plan](PLAN.md) has where things stand now. The kernel-side stand-ins come from
[HakiOS](https://github.com/oosexgang/hakios-xnu-kernel) (MIT/APSL), whose Darwin 26 notes
(`Documentation/darwin26-boot.md`) were the map. Their kernel is the same xnu-12377.121.6 release as
tansanrao's fork, so most of their patches applied as-is.

## 1. The root file system: tvOS on an SD card

The tvOS system volume is ~10 GB once decompressed, and the dyld shared cache alone is 2.4 GB:
no RAM disk on a 2 GB Pi. So the root is an HFS+ (case-sensitive) volume on the SD card.

**Kernel: `bsd/dev/arm/bcm_sdhci.c`.** A small SDHCI driver that publishes `/dev/sd0` and `/dev/rsd0`
as BSD block/char devices (memdev-style `bdevsw`/`cdevsw`, `DKIOC*` ioctls).
- Programmed I/O through the data port, 32-bit register accesses only: the BCM2835-family EMMC needs
  32-bit accesses, and QEMU's model of it (caps `0x052134b4`) has no SDMA. PIO also avoids cache
  maintenance and bounce buffers.
- Card init: CMD0, CMD8, ACMD41 (HCS), CMD2, CMD3, CMD9 (CSD v1/v2 capacity), CMD7, ACMD6 (4-bit),
  25 MHz. Reads/writes are CMD17/18/24/25 with auto-CMD12, 128 sectors per command.
- Boot-args: `sdhci=0x...` sets the controller base. The default is `0xFE300000`, which QEMU wires
  the card to; a real Pi 4 uses EMMC2 at `0xFE340000`. `sdclk=MHz` sets the base clock.
- `rd=sd0` makes `IOFindBSDRoot` bring the card up and root on it (`iokit/bsddev/IOKitBSDInit.cpp`).
- `bsd_init` skips root-volume authentication on BCM2711. There's no sealed system volume, so
  `FSIOC_KERNEL_ROOTAUTH` panicked: "rootvp not authenticated after mounting".

**The image: `build/sd/tvos.img`**, 16 GiB raw (QEMU wants a power-of-two SD size), sparse on the host.
```sh
ipsw fw aea ...                                   # 043-00671-281.dmg.aea -> 043-00671-281.dmg (APFS)
hdiutil attach -nobrowse -readonly -noverify -mountpoint deps/ipsw/extracted/mnt deps/ipsw/extracted/043-00671-281.dmg
mkfile -n 16g build/sd/tvos.img
hdiutil attach -imagekey diskimage-class=CRawDiskImage -nomount build/sd/tvos.img   # -> /dev/diskN
newfs_hfs -J -s -v tvOS /dev/diskN                # case-sensitive, journaled HFS+, no partition map
diskutil mount -mountPoint build/sd/root /dev/diskN
ditto --nopreserveHFSCompression --noacl deps/ipsw/extracted/mnt/ build/sd/root/
```
- `--nopreserveHFSCompression` decompresses every file. XNU's decmpfs needs the closed
  AppleFSCompression kexts for LZVN/LZFSE, so compressed files would be unreadable.
- **Ownership without sudo.** Files an ordinary user writes to an HFS+ image are recorded as that
  user's (uid 501), so the whole system would be owned by `mobile`. `tools/hfs-chown.py` fixes this
  offline. It walks the unmounted image's catalog B-tree and rewrites every record's
  `HFSPlusBSDInfo` owner and group to 0:0, except for the paths a manifest names.
  - The manifest (`build/sd/owners.txt`) comes from the IPSW volume mounted with `-owners on`:
    9,834 entries that aren't 0:0, mostly `root:admin` apps plus a few daemon home directories.
  - `scripts/prepare-tvos-root.sh` adds `owners-extra.txt` for the files we add.
- `scripts/mount-tvos.sh` attaches and mounts the image. `scripts/boot-tvos.sh` always detaches it
  before QEMU runs, so macOS and XNU never write the same volume.

## 2. Apple's launchd, and dyld's shared cache

With the SD root, `/sbin/launchd` (Apple's) is init. The first boot died in dyld:
```
shared_region: insert_submap(...): vm_map_enter(0x180000000,0x1c0000000,...) error 0x4
Library not loaded: /usr/lib/libSystem.B.dylib ... (no such file, no dyld cache)
```
- `vm_shared_region_create` always gives a 64-bit shared region's submap 16 KiB map pages.
- tansanrao's BCM2711 user maps use 4 KiB pages: the Cortex-A72 has no 16 KiB granule
  (`ARM64_USER_PAGE_SHIFT`).
- `vm_map_enter` refuses a submap whose page shift differs from the task's map.
- Fix (`osfmk/vm/vm_shared_region.c`): on BCM2711, 64-bit shared regions use `ARM64_USER_PAGE_SHIFT`.

HakiOS grows the shared region to 7 GiB for Darwin 27's cache. tvOS 26's cache is ~2 GiB, so BCM2711
keeps Apple's 6 GiB. tvOS for the A8 is plain arm64: there's no PAC to strip, so the cache and
corecrypto stay byte-for-byte Apple's, and the FIPS self-test passes unmodified.

## 3. What came over from HakiOS

| Piece | Where | Why tvOS needs it |
| --- | --- | --- |
| patches 0004-0007 | osfmk/ipc, osfmk/vm, bsd/kern, bsd/vfs | `rd=` hidden from `kern.bootargs` (launchd takes `rd=md0` for a restore ramdisk), `security.mac.lockdown_mode_state_public`, libxpc's message-filter query, `ATTR_CMN_FULLPATH`, exec diagnostics, `exec_deny` |
| `kern_minimac.c` | bsd/kern | AMFI and Sandbox MAC policy stand-ins (platform binaries = ad-hoc CodeDirectories) |
| `miniamfi*.c/.cpp` | libkern/amfi | the AMFI interface table: entitlements read from the code signature |
| `Mini*.cpp` | iokit/Kernel | IOSurface, IOMobileFramebuffer, AppleKeyStore, IONetworkStack, FairPlay, IOHIDResource, IOReport |
| networking | config | `NETWORK_BASE` back on (reverts tansanrao's 01630b36c): launchd and XPC need AF_UNIX |

The Pi doesn't have HakiOS's UEFI loader log, board drivers, GPU or slow cores. Those hooks are
answered by `osfmk/arm64/rpi_hakios_shim.c`: log lines go to the kernel console, and the display,
GPU and backlight hooks report "nothing here". `MiniIOSurfaceDrawn()` always answers "drawn",
since there's no GPU fence.

`BCM2711PlatformExpert::start` starts the stand-ins. MiniIOMobileFramebuffer copies swapped
IOSurfaces into the video console's framebuffer (`vinfo`), which the loader allocated from the
VideoCore mailbox.

## 4. launchd's boot tasks

The boot tasks are a plist embedded in `/sbin/launchd` (`Boot` dictionary): `mount-phase-1/2`,
`data-protection`, `fips`, `keybag`, `usermanagerd`, `launchd_cache_loader` and others.
- `launchd_unsecure_cache=1` (boot-arg, in `scripts/boot-tvos.sh`) has launchd take
  `System/Library/xpc/launchd.plist` without verifying `launchd.plist.sig`. That's what lets us trim
  the job cache (below).
- **keybag**: `keybagd --init` finds no `/private/var/keybags/systembag.kb` and no Secure Enclave,
  prints "REBOOTING INTO RECOVERY MODE" and reboots. Every boot did the same. Two changes:
  - MiniAppleKeyStore answers as a device without a passcode;
  - on BCM2711 the kernel refuses user-space `reboot()` and logs the caller, unless `rpi_reboot=1`.
  The boot task has `AllowCrash` and no `RequireSuccess`, so launchd carries on.
- `prepare-tvos-root.sh` writes:
  - `/private/var/keybags/persona.kb`, an empty v1 persona manifest. Without it usermanagerd aborts
    and runningboardd/backboardd wait.
  - the migration plist naming 23L243, so DataMigrator doesn't run.
  - FrontBoard/BackBoard watchdog prefs (`FBDisableWatchdog`, `BKNoWatchdogs`, launch watchdog
    scale 20), since TCG is slow.

## 5. Jobs that can't run here

`tools/trim-jobs.py ROOT` rewrites the job cache. It keeps the original as `launchd.plist.orig`
and drops jobs for hardware we don't have:
- **watchdogd**: finds no watchdog kext and traps; its exit panics the kernel.
- PerfPowerServices: busy-loops; the kernel's `exec_deny` refuses it anyway.
- Wi-Fi, Bluetooth, nearbyd, SEP, NFC, biometrics, software update, obliteration, restore, USB,
  thermal monitor, osanalytics.

371 of 395 jobs are kept.

## 6. Device identity

configd threw an uncaught NSException inside `SCPreferencesSetValue(prefs, "Model", nil)`: the
hardware model was nil.
- The frames were found by solving configd's ASLR slide from the return addresses (each must follow
  a `bl`/`blr` in its `__text`), then reading the CFString it passed.
- tvOS learns what it runs on from the device tree. `tools/mkidentity-tv.py` takes the root and
  `/product` properties from the IPSW's `DeviceTree.j42dap.im4p` (`ipsw img4 im4p extract`).
- The loader (`loader/Identity.c`, built with `IDENTITY=...`) copies them into its own tree, adding
  `/product`, `/options` and `/chosen/display-size` (1280x720, scale 1).
- Values iBoot fills in (serial number, region, model number) are given made-up values.
- The generated `build/identity/identity.h` holds Apple data and isn't committed.

## 7. NVRAM

The loader's tree has an `/options` node, so IOKit starts its NVRAM driver. The driver needs the
NVRAM that iBoot hands over in `/chosen`. Without it the kernel panicked: "IONVRAMCHRPHandler
creation failed".

`mkidentity-tv.py` now writes a third section, extra `/chosen` properties:
- `nvram-bank-size` 0x2000 (J42d's own) and `nvram-bank-count`/`nvram-current-bank`;
- an empty CHRP image in `nvram-proxy-data`: Apple header and one "common" partition, Adler-32 as
  HakiOS builds it;
- what iBoot reports about the chip: `chip-id` 0x7000, `board-id`, `unique-chip-id`,
  `crypto-hash-method` sha1, the security fuses, MAC addresses;
- an empty `/chosen/manifest-properties` node, which libimage4 opens at start.

## 8. Reading what daemons say

The interesting messages are in the unified log, and the device has no log reader.
- `tools/trim-jobs.py --verbose label,...` gives those jobs `OS_ACTIVITY_DT_MODE=YES` and points
  their stdout/stderr at `/dev/console`. Their `os_log` lines then appear on the serial port.
- launchd's own log is written to `/private/var/log/com.apple.xpc.launchd/launchd.log` on the SD
  image (`scripts/mount-tvos.sh` to read it).
- There is no RTC, so the guest's clock reads 1969. Files the guest wrote are found by
  `find -mtime +10000`, not `-newer`.
- An abort prints the caller chain and the shared cache slide (`userabort:` lines). Symbolize with
  `ipsw dyld a2s <dsc> $((addr - slide)) --cache build/dsc/a2s.cache`. The `--cache` path must be
  writable; the mounted IPSW isn't.

## 9. Containers: data protection and personas

backboardd aborted in `-[BSSystemContainerForCurrentProcessPathProvider libraryPath]`, because
`NSURL fileURLWithPath:` got nil. lsd had the same problem with its group container. Both get
these paths from containermanagerd, which exited during startup:

1. **"Failed to setclass(4) on directory ...: Inappropriate ioctl for device".** The kernel has no
   `config_protect` and HFS+ has no cprotect. On BCM2711, `fcntl(F_SETPROTECTIONCLASS)` is now
   accepted and every file reports class D, "no protection" (`bsd/kern/kern_descrip.c`).
2. **"Failed to fetch persona list ... No such file or directory".**
   - The BCM2711 config was missing `config_personas`; it's on now.
   - Even with it, usermanagerd creates no persona for the mobile user. On an Apple TV that happens
     during setup ("No user entries on the manifest, may be first creation/erase install scenario").
   - containermanagerd then refuses every client ("client had incorrect persona").
   - As HakiOS does on iOS, containermanagerd is told personas aren't supported:
     `userland/libtvpi` replaces `+[MCMUserIdentityCache personasAreSupported]`.

**Getting the library in.** launchd strips `DYLD_*` variables from job descriptions. HakiOS' kernel
adds `DYLD_INSERT_LIBRARIES` itself at exec, for the programs named in the sysctl
`kern.exec_inject`; the AMFI stand-in allows inserted libraries.
- HakiOS' own init sets that sysctl. Here Apple's launchd is init, so on BCM2711 the kernel defaults
  it to `/usr/local/lib/libtvpi.dylib containermanagerd backboardd`.
- Boot-arg `exec_inject=LIB,NAME,...` overrides it (commas for spaces).
- `libtvpi` is built against the tvOS 27.2 SDK (`userland/libtvpi/build.sh`) and ad-hoc signed.
  `prepare-tvos-root.sh` installs it.

## 10. The window server: drawing without a GPU

Once it had its containers, backboardd behaved like a real window server:
- it opened the framebuffer;
- it created its page surfaces;
- it started PineBoard and then PreBoard, the "alternate system app" for data migration;
- it ran the Apple-logo boot overlay.

But the screen stayed black. Every frame did `SwapBegin` then `SwapCancel`, never `SwapEnd`.
- `MiniIOMobileFramebuffer` logs the user-space caller chain of the first `SwapCancel` calls
  (`usercall:` lines, `user_call_trace()`). They come from
  `CA::WindowServer::IOMFBDisplay::finish_update`, which cancels when `copy_surface` fails.
- There's no GPU ("Failed to initialize Metal or OpenGLES contexts!"), so CoreAnimation renders with
  its software renderer.
- tvOS then copies each finished frame into the display's page surface through the hardware
  scaler: `CA::ScalerUtil::get_io_service()` looks for `AppleM2ScalerCSCDriver` and drives it
  through IOSurfaceAccelerator.
- Without that service, `copy_surface` doesn't even try, and the frame is dropped.

Two changes in libtvpi, for backboardd:
- **The copy is done by the CPU.** `CA::WindowServer::IOSurface::copy_iosurface` is a virtual
  function. Its vtable entry, slot 0xb8 of `CA::WindowServer::IOSurface`, is replaced with a
  function that locks both IOSurfaces and copies the rows, scaling to the nearest pixel if the
  sizes differ. The entry is checked against the 23L243 address before it's touched.
- **CoreAnimation is told a scaler exists.** `get_io_service()` keeps its result in two statics: a
  `dispatch_once` token and `scaler_service`. Both are filled in before CoreAnimation looks, with
  the framebuffer's service port, so `copy_surface` calls `copy_iosurface`.

The display is announced as 1920x1080 (`/chosen/display-size`), the size tvOS renders its
interface at. MiniIOMobileFramebuffer scales each swap to the real 1280x720 framebuffer.

The first frame on the Pi's framebuffer is tvOS's boot logo:

![tvOS boot logo on QEMU raspi4b](tvos-bootlogo.png)

## 11. PreBoard and the failed-boot count

With frames reaching the screen, the next thing tvOS drew was PreBoard's **Recovery Mode** screen,
real UIKit interface rendered by tvOS's own system app:

![PreBoard's Recovery Mode on QEMU raspi4b](tvos-preboard-recovery.png)

PreBoard wasn't there for a data migration. `com.apple.migration.plist` already named this build,
and the last migration had succeeded. It was there because of PineBoard's **failed-boot count**:
- PineBoard reads `/var/mobile/Library/Caches/com.apple.PreBoard/BootCount` at each launch and
  adds one ("Boot count:45 / Incremented boot count to 46").
- PineBoard clears the count only "prior to sleep". A test boot that just gets switched off never
  clears it.
- After enough of those, DataMigrator blocks the primary system app and opens PreBoard. PreBoard
  takes over the screen with Recovery Mode, offering Reset All Settings, Restore and Restart, and
  records it in `RecoveryActions`.
- backboardd then kills PineBoard as the blocked system app.

`prepare-tvos-root.sh` now deletes `BootCount` and `RecoveryActions` every time it runs, so
`update-tvos-sd.sh` before a boot starts the count at zero.

The kernel config is now `xsmall` rather than `bsmall`. With bsmall, tvOS filled the vnode table
("vnode: table is full, 750 desired").

### Running QEMU on the image

- The image is a journaled HFS+ volume (`newfs_hfs -J`).
- Two QEMUs writing to it at once corrupted the catalog once. `fsck_hfs -fy` repaired it.
- `boot-tvos.sh` now refuses to start while another QEMU has the image open.

## 12. PineBoard: waking a TV that has no HDMI port

Once the count was cleared, PineBoard stayed the system app and started Setup (`com.apple.purplebuddy`).
But the screen showed one frame and then nothing: the window server swapped no more surfaces. For 15
minutes PineBoard logged `[PBSDisplayManager] Waiting for latches to close... wait complete, timed out`,
then put the "TV" to sleep for idleness.

Disassembling `-[PBDisplayManager wakeDisplayWithReply:]` showed the cause:
- It opens two latches, `WakeComplete` and `DisplayIDStable`.
- It calls `-[SSDisplay setState:2 completion:]` (ATVSystemState.framework).
- It closes `WakeComplete` only if the completion reports success, and retries twice otherwise.
- SSDisplay powers the HDMI output through an `IOAVController` (`IOAVControllerWakeDisplay`). The Pi
  has none, so `_startIOAV` fails, the completion gets an error, and the latch never closes.

libtvpi is now also injected into PineBoard (the kernel's `exec_inject` default names it). It replaces
`-[SSDisplay setState:completion:]` with a method that calls `completion(YES, nil)`, because the Pi's
framebuffer is always on.

The framebuffer notification types IOMobileFramebuffer can register, from its `NotifyCallbackFuncs`
table (useful for MiniIOMobileFramebuffer):

| type | callback |
|---|---|
| 0 | `IOMobileFramebufferHotPlugNotifyFunc` |
| 1 | `IOMobileFramebufferPowerNotifyFunc` |
| 3 | `FrameInfoNotifyFunc` |
| 4 | `IOMobileFramebufferCRCNotifyFunc` |
| 5 | `IOMobileFramebufferVsyncNotifyFunc` |
| 6 | `NeedSwapNotifyFunc` |
| 7 | `RelbufinfoNotifyFunc` |

backboardd registers 5 and 6.

## 13. Refreshes: what tvOS' window server expects from a vsync

After the wake fix, Setup (`TVSetup`, bundle `com.apple.purplebuddy`) launched and presented its first
screen (`SATVHelloViewController`, the cursive "hello"). Yet the window server swapped only a handful of
frames, then went silent.

`ustacks=backboardd ustacks_at=420` showed every backboardd thread idle in `mach_msg`, including
`CA::Render::Server::server_thread` and `CA::WindowServer::IOMFBServer::thread_body`. So the window server
wasn't stuck: it didn't think anything was due.

`CA::WindowServer::IOMFBServer::vsync_callback(fb, t0, t1, x, server)` (QuartzCore, 23L243):
- It takes `t1 + x` as the time of the **next** refresh.
- It renders only if that time is at or after the earliest pending update, `this+0x488`.
- Otherwise it just collects, counts down `this+0x578`, and turns refreshes off at zero.
- `set_next_update` turns them back on only for an update due earlier than the one still pending.

On Apple's hardware `x` is the refresh period. MiniIOMobileFramebuffer, from HakiOS for iOS, sent a
refresh **count** there. So CoreAnimation always believed the next refresh was "now" and every update a
frame away: it never rendered a client's update. It drew only when the display state changed (boot logo,
power-off).

The fixes are in `iokit/Kernel/MiniIOMobileFramebuffer.cpp`:
- The vsync notification's third value is now the refresh period in mach ticks.
- New boot-arg `fb_vsync_keep` (default 1): refreshes go on after the window server turns them off. Its
  callback copes with refreshes it didn't ask for, and late refreshes under TCG can no longer strand a
  pending update.

## 14. Skipping Setup

Setup's first screen waits for a Siri Remote to pair, and the Pi has no remote yet. `prepare-tvos-root.sh`
writes `com.apple.purplebuddy.plist` with `ForceNoBuddy`, `SetupDone` and `SetupFinishedAllSteps`.
`BYSetupAssistantNeedsToRun()` (SetupAssistant.framework) returns NO on `ForceNoBuddy` ("... is NO due to
ForceNoBuddy."), and PineBoard goes to the Home screen. `SETUP=1 scripts/update-tvos-sd.sh` removes the file
to run Setup again.

### Seeing an app's own log

`exec_env=NAME,...:OS_ACTIVITY_DT_MODE=YES`, with libtvpi injected into those programs (for example
`exec_inject=/usr/local/lib/libtvpi.dylib,containermanagerd,backboardd,PineBoard,TVSetup`), mirrors their
unified log to stderr. libtvpi then points stderr, which is `/dev/null` for apps and XPC services, at
`/dev/console`.

## 15. Input: the serial console as a keyboard

QEMU's raspi4b has no USB host controller our kernel drives and no Bluetooth, so there is no remote or
keyboard. What it does have is the PL011 serial port, which already takes input (`serial=3`). The keystrokes
go from there to tvOS's HID event system in three steps:

1. **Kernel: `/dev/tvpi-keys`** (`bsd/dev/arm/tvpi_keys.c`, BCM2711 only). `cons_cinput()` in
   `bsd/dev/arm/km.c` gives each byte from the serial input thread to `tvpi_keys_take()` first. While a program
   holds the device open, the byte goes into a 512-byte ring for it instead of `/dev/console`'s tty, which
   nothing in tvOS reads. The node is mode 0666 because backboardd runs as `mobile`. Only one reader can have it
   open at a time; anyone else gets EBUSY. `read()` blocks, and `O_NONBLOCK` is honoured: the reader needs it
   to tell a lone Escape from the start of an arrow's escape sequence. On close, keys go back to the console.
2. **backboardd: virtual HID services** (`userland/libtvpi/libtvpi.m`, "keys from the serial console"). A
   thread waits 3 s for backboardd's event server, then makes two services through
   `IOHIDVirtualServiceClientCreateWithCallbacks`: a keyboard (page 1, usage 6) and a consumer control
   (page 0xc, usage 1). This is HakiOS's method (`userland/src/inject.c`): a service made while the event
   server is still starting may never be opened, so it is made again until `DeviceOpenedByEventSystem` is
   set on it.
3. **Keys to events.** Each key from the serial console is sent as a down then an up `IOHIDEventCreateKeyboardEvent`, 30 ms
   apart.
   tvOS handles a keyboard the way it handles a Bluetooth one:

   | Typed | HID usage | tvOS |
   | --- | --- | --- |
   | arrows (`ESC [ A`..`D`), or w a s d | keyboard 0x52 0x51 0x4f 0x50 | move the focus |
   | Return | keyboard 0x28 | select |
   | Escape, Backspace | keyboard 0x29 | Menu (back) |
   | `m` | consumer 0x40 | the remote's Menu |
   | `h` | keyboard 0x29, held for 1.2 s | Home, from anywhere |
   | `t` | consumer 0x60 | the remote's TV button |
   | space | consumer 0xcd | play/pause |

`scripts/qemu-run.sh` now attaches the serial port to a socket, `build/qemu/serial.sock`, and keeps
`serial.log` as its log file. To send keys, run `scripts/tv-key.sh right select menu ...`, or type
interactively with `nc -U build/qemu/serial.sock`.

Checked on QEMU: Right moved the focus from Photos to Settings (`docs/tvos-input-focus-settings.png`),
Return opened Settings (`docs/tvos-settings.png`), Down moved down its list, and Escape went back to the Home
screen. Pressing keys also resets PineBoard's idle timers.

### A USB keyboard

A USB keyboard's keys don't go through the serial console's bytes. The kernel's driver (`bcm_usb_kbd.h`, `bcm_usb_hid.h`) puts each
change of a key into `/dev/tvpi-hid` as a record of page, usage and down or up, and libtvpi's second thread sends it on as the
same HID event. So tvOS sees real keys: letters with Shift, keys that are held, two at once. It repeats a held arrow by itself.

- Letters reach apps as `UIPress.key`; the keyboard of our apps (`userland/common/kit.m`) types with them. Return after typing is
  Done; after an arrow it presses the key on the screen.
- Escape is Menu; held for a second it goes to the Home screen. The Home key does that at once, and so does AC Home (0x223)
  of an air-mouse remote. tvOS takes 0x223 itself only as Back.
- Keypad Enter is Return, the Menu key the remote's Menu. Power does nothing.
- While nobody reads `/dev/tvpi-hid` (an old libtvpi, the console system), the keys arrive as serial bytes, as before.

Typed keys are never logged: they may be a password. `scripts/test-usb-keyboard.sh` also unplugs the keyboard and plugs it in again.

### The screen saver

After five minutes without a key the picture went black and no key brought it back. That wasn't sleep: it was the screen saver
(`IdleScreen`), which can't draw anything here. A key reached PineBoard, but the saver never finishes appearing, and PineBoard waits for
that before it takes it away. libtvpi, in PineBoard, now sets the saver to never start (`ActivationDelay` 0 in
`com.apple.TVScreenSaver`) unless a time was chosen in Settings. Checked in QEMU: after seven idle minutes the picture is there
and the next key moves the focus.

### A spinlock timeout under QEMU

One boot panicked with `Ticket spinlock[...] timeout after 7847375 ticks; cticket: 0x78, ..., waiting for
0x78, current owner: 0`. The lock was free when the panic fired: the waiter's own ticket had come up. The
waiting vCPU had simply not run for longer than `TLockTimeOut`, which is half of `LockTimeOut`, about 55 ms at
the 54 MHz timebase. QEMU's vCPUs are host threads, and macOS can deschedule one for that long. `boot-tvos.sh`
now passes `slto_us=1000000 tlto_us=1000000`, which gives spinlocks 1 s. Real hardware would not need this.

## 16. lsd and personas

lsd used to abort once each boot, and launchd started it again: `-[__NSSetM addObject:]: object cannot be
nil`, raised in a block of `-[_LSPersonaDatabase updatePersonasInDatabase]`. For each app record it collects
the associated personas. When there are none, it makes a default `_LSPersonaWithAttributes` and adds that
persona's unique string to a set. The string is nil, because the kernel has no personas (section 9). libtvpi is
now injected into lsd too (`EXEC_INJECT_DEFAULT` ends in `lsd`) and replaces the method with one that does
nothing. With no personas, there is nothing for it to record. Checked: lsd runs the whole boot as one process
("persona update skipped (no personas)"), and there is no `userabort`.

## 17. Performance: where the processors went

Measured with the kernel's `top` (boot-args `ustacks=top ustacks_at=30 ustacks_ms=30000`: each process's share of
the processors every 30 s; 400% is all four), and with stack samples of the busy processes (`ustacks=NAME,NAME,...`,
now a list).

**The idle Home screen kept all four processors busy (about 397%)**, almost none of it the user interface:

| Cause | Cost | Fix |
| --- | --- | --- |
| imagent (iMessage), parsecd (Siri suggestions), homed (HomeKit), analytics, iCloud, Siri: no account, network or use here | imagent 120-210%, parsecd 80-90%, homed 30-45% | `trim-jobs.py` LEAN list, on by default (`--full` keeps them) |
| `tvosupdated` and `sucontrollerd`: software updates, whose `softwareupdated` is not there. After some 20 hours up they ask each other about 200 times a second without end | 1.4 processors, and a log written to the stick all the time | both in `trim-jobs.py`'s DENY list; Settings opens without them (`HVF=1 scripts/test-settings-network.sh`) |
| SiriHeadlessService, once assistantd was gone: reconnects at once, for ever; launchd answers and logs each lookup | itself 73%, launchd 120%, logd 34% | SiriHeadlessService in LEAN too |
| audiomxd's Bluetooth audio HAL plugin: no bluetoothd, so `com.apple.BTAudioHALPlugin.xpc` is looked up some 220 times a second (53,000 in 4 minutes) | audiomxd 46%, launchd 90% | `prepare-tvos-root.sh` moves `BTAudioHALPlugin.driver` out of `Plug-Ins/HAL` (`BT_AUDIO=1` puts it back) |

The lookup storms were found with libtvpi's `TVPI_XPC_TRACE`: boot-args
`exec_inject=/usr/local/lib/libtvpi.dylib,...,NAME exec_env=NAME:TVPI_XPC_TRACE=1` print every mach service NAME
connects to (the first three times for each, then every 100th). After the three fixes the idle Home screen is
**about 45% busy**.

**Boot: 30 s of nothing, and an occasional hang.** `IOKitInitializeTime()` waits up to 30 s for an `IORTC`, which
the Pi does not have: every boot sat idle there (the first `top` at 30 s found 0%), and now and then the 30 s timer
never fired and the boot stopped for good after "using N buffer headers" (seen twice in about 15 boots, with and
without a QEMU window; the last kernel line is `suspend_cluster_powerdown_locked`). On BCM2711 the wait is now 0
(`iokit/Kernel/IOStartIOKit.cpp`). The Home screen's app starts 184-197 s after QEMU does (`tools/boot-bench.sh`),
from about 240 s, and none of the boots since has hung. Why a lone long timer can be lost is not understood yet;
if a boot stalls with all processors idle again, that is the place to look.

**The frame rate: 2-3 frames a second while the focus moves**, and about 400 ms from a key to the first change on
the screen (`tools/key-latency.py`). The kernel's part is 15-23 ms a frame (copying and scaling 1920x1080 to the
1280x720 panel). The rest is CoreAnimation's software renderer in backboardd: `CA::OGL::SW::scan_convert`, spread over
the four processors with `dispatch_apply`, and in it `image_sampler<ARGB8>` -- filtered texture sampling, pixel by
pixel, under QEMU's instruction translation. The Top Shelf picture fills the screen behind everything and changes
with the focus, so most of a frame is drawn again for each move. Reduce Transparency and Reduce Motion
(`LITE_UI=1 scripts/update-tvos-sd.sh`) did not change the frame rate measurably and are off by default.
Fewer pixels to draw (a 720p interface) is the lever that is left; tvOS's interface is laid out in 1920x1080 points,
which is what makes that hard.

Two smaller fixes from the same work: `update-tvos-sd.sh` and `mount-tvos.sh` refuse to run while a QEMU has the
image open (macOS and the guest would both write the volume), and the escape-sequence wait in libtvpi was measured
not to matter (single-byte keys are as slow).

## 18. HVF: 60 frames a second

Instead of QEMU translating every instruction (TCG), `HVF=1 scripts/boot-tvos.sh` runs the guest's processors
on the Mac's own cores through Hypervisor.framework. raspi4b's Cortex-A72s are given without EL3 and EL2
(`-global cortex-a72-arm-cpu.has_el3=off -global cortex-a72-arm-cpu.has_el2=off`), which HVF refuses, and the
kernel needed three changes:

- **PAN.** The M3's cores implement Privileged Access Never, which a Cortex-A72 does not have, so under TCG it never
  mattered that XNU leaves SCTLR_EL1.SPAN clear. Under HVF every exception into the kernel set PSTATE.PAN, and the
  first `copyin` faulted with a permission fault (ESR 0x9600000f in `_bcopyin`) that the kernel then took again,
  forever, with the processor fully busy. On BCM2711 `SCTLR_OTHER` now includes `SCTLR_PAN_UNCHANGED`
  (`osfmk/arm64/proc_reg.h`).
- **A fault-loop detector.** `handle_abort` (`osfmk/arm64/sleh.c`) counts the same fault (pc, far, esr) taken again
  and again and, at the 1000th, prints it once with an `AT S1E1R` translation of the address. That is how the PAN
  loop above was found; it costs nothing otherwise.
- **SD with DMA.** The SD driver (`bsd/dev/arm/bcm_sdhci.c`) moved every 4 bytes through the data register. Under
  TCG an access to a device is cheap. Under HVF each one leaves the guest, and reading the system from the card
  took minutes: PineBoard came up about 6 minutes after QEMU started. QEMU's model of the controller can do
  SDMA and ADMA2 but raspi4b's capabilities register says it can't, so `patches/qemu-raspi-sdhci-dma.patch` adds the
  two bits and `scripts/build-qemu.sh` builds QEMU 11.1.4 with it (`--disable-pvg`: apple-gfx doesn't build with the
  macOS 27 SDK). `scripts/env.sh` uses that QEMU when it exists. The driver now uses ADMA2 when the capabilities
  offer it: one command for up to 2 MiB, a descriptor for each physically contiguous piece of the buffer, and cache
  cleaning around it. `sd_dma=0` keeps programmed I/O. The addresses given to the controller are physical, right for
  QEMU; a real Pi 4's EMMC2 hasn't been tried.

Measured on an M3 Pro, with the Home screen and the focus moved left and right every 250 ms (the kernel's `fps:` lines
and `tools/key-latency.py`):

| | TCG | HVF, SD by PIO | HVF, SD by ADMA2 |
|---|---|---|---|
| QEMU start to the Home screen app | 184-197 s | about 6 min | 94 s |
| frames a second, focus moving | 2-3 | 30-32 | 57-60 |
| the kernel's part of a frame | 15-23 ms | 0.7-0.9 ms | 0.5-0.6 ms |
| key to first change on screen (median) | about 400 ms | 243 ms | 175 ms |

With ADMA2, 95 frames in 100 follow the one before within 21 ms. The rest are hitches of 50-90 ms, several a minute.
The jump from 30 to 60 frames a second came from the SD change alone: programmed I/O kept processors busy in the
driver while the window server was drawing, and a frame that missed a refresh waited for the next one.
`tools/key-latency.py` includes a screendump of up to tens of milliseconds, so the latency in the table is an upper
bound.

HVF is a way to develop quickly on a Mac, and these numbers are the Mac's cores. A real Pi 4 (Cortex-A72s at 1.5 GHz,
everything drawn by the processor, no GPU driver here) hasn't been measured.

## 19. Networking

QEMU's raspi4b has no network card: it doesn't model the Pi 4's GENET Ethernet, and the one USB controller it
has is DWC2. `patches/qemu-raspi.patch` adds a virtio-mmio slot (virtio 1.0) where GENET would be, at
0xFD580000. With `-netdev user,id=n0 -device virtio-net-device,netdev=n0`, a virtio-net card sits in that slot.
The slot has no interrupt; wiring one to the GIC from the machine's init hit an empty GPIO list, so the driver polls.

- **Kernel: `bsd/dev/arm/tvpi_vnet.c`.** At `bsd_init`, after the Ethernet family, the driver finds the device,
  negotiates `VERSION_1` and `MAC`, and sets up a 64-entry receive queue and transmit queue in static kernel memory.
  It attaches `en0` with the BSD interface KPI (legacy output model, like `feth`). A kernel thread looks at both
  rings every millisecond (`vnet_poll_us`). A second after boot the driver gives en0 QEMU user networking's address
  (10.0.2.15/24) and a default route through 10.0.2.2: `SIOCAIFADDR` and an `RTM_ADD` on a routing socket from inside
  the kernel. `vnet=0` disables it. On a real Pi it must stay off, because 0xFD580000 is GENET's registers there.
  (The Pi's own Ethernet, and QEMU's model of it, are section 26.)
- **configd: libtvpi.** configd's interface namer only knows interfaces from IOKit's `IONetworkInterface`, which
  this kernel doesn't have. So IPConfiguration never manages en0, IPMonitor never makes it primary, and
  mDNSResponder has no DNS server. libtvpi is now injected into configd as well (`EXEC_INJECT_DEFAULT`). Inside
  configd it waits for en0's address, then writes a service for it into the dynamic store, as IPConfiguration would:
  `Setup:` and `State:/Network/Service/<id>/IPv4` and `/DNS` (QEMU's DNS server, 10.0.2.3), plus the service order.
  IPMonitor does the rest.

With a packet capture (`-object filter-dump,...`) the guest's traffic, a minute after the Home screen, was:
- ARP for the gateway and the DNS server;
- DNS for `time.apple.com`, then NTP with Apple's time servers;
- DNS for iCloud, OCSP and software-update hosts, then about 250 HTTPS connections.

Left over:
- tvOS starts checking for (and may download) a software update as soon as it's online.
- Settings showed nothing for en0, because it reads the same IOKit-based interface list. With GENET (the Pi, and
  QEMU's `RPX_GENET=1`) it now shows the Ethernet connection; see section 26, "What Settings reads". The
  virtio-net path (`tvpi_vnet`) still has no IOKit entry, so there libtvpi's keys stay and Settings still shows
  nothing.

## 20. Setup with keys

`SETUP=1` brings up TVSetup, which reaches its first step, `SATVHelloStep`, and presents `SATVHelloViewController`.
The screen stays black: two frames in a minute. TVSetup starts the factory remote pairing (`SATVRemotePairingController`,
over Bluetooth, which has no device here) and doesn't react to keys from the serial port, which backboardd does
receive. TVSetup has code for pairing a Bluetooth keyboard and a proximity-paired remote, so getting past Hello means
making TVSetup believe a remote is paired, or skipping the step. Not done. `ForceNoBuddy` (section 14) stays the default.

## 21. The remaining pauses

With HVF and SD by ADMA2, moving the focus continuously for 60 s averaged 57.4 frames a second, but 12 frames took
over 34 ms (the longest 82 ms), spread over 7 of the 60 seconds. This was measured without stack sampling and with
networking on. The pauses line up with HeadBoard creating new surfaces: Top Shelf pictures, 1920x1080 and 400x240,
decoded and handed to the window server as the focus reaches a new app. They also line up with daemons starting
(fairplayd, memorystatus demotions). The kernel's part of a frame stays under 1 ms, and the network thread doesn't
show up. These pauses are the apps' own work on four virtual processors; finding where it waits is the next step,
with `ustacks=HeadBoard` around one.

## 22. A real Raspberry Pi 4

A 4 GB Pi 4B booted XNU with all four CPUs and reached `init: startup PASS` and `darwin#`
in IMG_2996 at 35 seconds. The console loader SHA-256 was
`3eec0c01e6605058387b3ba67ed461b0cd0af31d15c075294f5243c1540f6b7a`.
The earlier CPU 1 timeout in IMG_2995 did not recur. The console mounts `md0`, a small RAM
disk that contains the shell. It does not contain PineBoard.

### tvOS on the Pi 4B: the Home screen from a USB stick

On 2026-12-12 the same 4 GB Pi 4B booted tvOS from a 64 GB SanDisk Ultra USB 3 stick to the Home screen
(HelloTV's "Hello, world" and the app row, photo IMG_3001), about 3.5 minutes after the kernel started, with all
four CPUs. Keys sent over the serial cable moved the focus (`scripts/tv-key.sh`). Milestones on the serial log,
counted from the loader's `Entering XNU at EL1`: the USB stick and its HFSX partition at 12 s, launchd at 14 s,
corecrypto's FIPS self-tests passed at 17 s, PineBoard started at 24 s, its 1920x1080 surfaces at 219 s and
HeadBoard's at 231 s. Most of the wait is the first boot's app scan (`lsd`) under the Apple logo.

By 24 December a boot of the same board takes about 30 s: launchd at 4 s, PineBoard at 7 s, the window server on the GPU at 23 s,
HeadBoard at 26 s and the Home screen moving at 29 s. The three boots before it had HeadBoard at 28-31 s.

**The first attempt died of SIGILL in launchd** (IMG_2997): `initproc failed to start`, launchd ended by signal 4.
The Pi 4's Cortex-A72 was built without the Cryptography Extension (`ID_AA64ISAR0_EL1` = 0x10000: CRC32, no
AES/SHA1/SHA256/PMULL). Every Apple CPU has it, tvOS's userland (corecrypto) runs `AESE` without asking, and the
kernel's `BCM2711.h` even advertised it in the commpage. QEMU's `cortex-a72` model has the extension, which is why
every QEMU run passed. Fixes:
- `patches/qemu-a72-nocrypto.patch` makes QEMU's A72 report the Pi 4's ID registers, so such code faults in QEMU
  too (`RPX_A72_CRYPTO=1` restores the extension). With it, the unchanged kernel reproduced the hardware panic
  exactly.
- `osfmk/arm64/bcm2711_crypto_emu.h`: the undefined-instruction handler computes the 16 instructions (AESE, AESD,
  AESMC, AESIMC, SHA1C/P/M/H/SU0/SU1, SHA256H/H2/SU0/SU1, 64-bit PMULL/PMULL2) on the saved vector registers and
  steps past them. `tools/cryptoemu-test/run.sh` compares it with the Mac's own instructions (20,000 random
  inputs each) and checks the opcodes against clang's assembler.
- `BCM2711.h` no longer defines `__ARM_V8_CRYPTO_EXTENSIONS__`, and a user process that dies of an undefined
  instruction gets its pc and opcode logged.

Emulated AES costs a trap per instruction, so crypto-heavy work (DRM, TLS) will be slow.

**The serial console.** A USB-serial adapter (CP2102, 115200 8N1) on the header: adapter GND to pin 6, adapter RX
(white on the common cable) to pin 8 (GPIO14, the Pi's TX), adapter TX (green) to pin 10 (GPIO15). Leave the red
5 V wire off when the Pi has its own supply. `tools/serial-log.py` records it with timestamps and survives the
adapter dropping off USB; `scripts/tv-key.sh` sends keys to it when no QEMU is running. A USB keyboard works too (below). A yellow lightning bolt at the top right of the screen
is the firmware's under-voltage warning: use a 5.1 V, 3 A supply.

**A USB keyboard.** `bsd/dev/arm/bcm_usb_kbd.h` runs a kernel thread next to the stick's driver on the same xHCI.
Its keys go into the serial-console input path, so they reach tvOS the same way serial keys do (section 15).
Arrows move the focus, Return selects, Escape or Backspace is Menu, Home or `h` is Home and Space is play.
Holding an arrow repeats it. The thread:

- polls the USB 2 root ports once a second;
- configures a hub it finds. All of the Pi 4's USB 2 traffic goes through the VL805's built-in USB 2.0 hub, so a
  low- or full-speed keyboard there needs the hub's transaction translator. The thread sets the TT fields
  (hub slot, port, MTT, think time) in the xHCI contexts;
- addresses a HID device behind the hub or on a root port, reads its report descriptor, and polls its interrupt
  endpoint;
- notices unplug and replug.

Events for the keyboard and the stick share one event ring, so each side hands off events that belong to the other.
The keyboard can go in any port, beside the stick. The driver does not use the mouse pointer, and it does not
support gamepads, a hub plugged into a hub, or USB 3 keyboards. A rejected device is logged with its VID:PID and
interfaces (`usbkbd: hub port 3: 1915:1025 ...`).

**Air-mouse remotes.** The first one tried on the Pi was a 2.4 GHz air mouse with a keyboard on the back: Nordic
receiver `1915:1025`. The hub and transaction translator worked the first time. The driver still turned it down
("not a boot keyboard") because its one HID interface is class 3/0/0. It sends four reports, each starting with a
report ID:

| ID | Kind | Contents |
|---|---|---|
| 1 | Consumer control | a 16-bit usage |
| 2 | Keyboard | the boot layout |
| 3 | Mouse | |
| 4 | System control | |

`tools/usbhid-test/hidcap.c` recorded each button on the Mac. The arrows, OK (Enter) and Menu (Application, 0x65) are
keyboard keys. Back (AC Back 0x224), Home (AC Home 0x223), Play/Pause (0xcd), volume and track are consumer keys.
`bsd/dev/arm/bcm_usb_hid.h` therefore parses the report descriptor to find the keyboard keys, modifier bits and
consumer keys. It also maps the consumer keys to tvOS keys: Back is Menu, Home is Home, Play/Pause is play.
A boot keyboard whose descriptor can't be parsed falls back to the boot protocol. `tools/usbhid-test/run.sh` checks
the parser on the host, under ASan and UBSan:

- the remote's own descriptor, with its captured reports replayed;
- QEMU's `usb-kbd` descriptor;
- 200,000 random descriptors.

`scripts/test-usb-keyboard.sh` boots the USB image in QEMU with a `usb-kbd` behind a `usb-hub`. It checks that Right
moves the focus, unplugs the keyboard and plugs it back in with `device_del`/`device_add`, then checks that Right
still works. QEMU's sysbus-xhci zeroed its own default slot count and so reported 1 slot, which failed the
keyboard's Enable Slot command with "No Slots Available". `patches/qemu-pi4-xhci.patch` now sets 32 slots, as on
the VL805. QEMU's hub is full speed and has no transaction translator, so the high-speed-hub TT path is tested only
on the Pi.

**Performance on the Pi.** The kernel prints a `pi:` line to serial every 10 s (`bcm_usb_kbd.h`). It reports:

- the ARM clock, both as the firmware sees it and from the cycle counter;
- throttle flags and temperature;
- crypto traps per second.

On the Home screen it showed two causes of the slow UI (video IMG_3002).

- **The firmware drops the ARM to 600 MHz about a minute after power-on** and stays there until an OS asks for
  more. Linux's cpufreq asks; we didn't. Throttle flags were 0 and the board was at 45 C: it wasn't under-voltage
  or heat. The kernel now asks for the maximum with SET_CLOCK_RATE (0x00038002, clock 3) and checks every 10 s.
  `pi: ARM clock set to 1500 MHz: ok`, and the cycle counter stays at 1500 MHz past the first minute.
- **Emulated crypto.** In QEMU, user code trapped up to ~409,000 times a second while the UI came up. The trap
  handler now keeps emulating the crypto and plain SIMD instructions that follow (EOR, ORR, ADD .4S/.2D), up to 256
  per trap. The peak fell to ~85,000 traps a second for 2.2 million instructions; on the Pi, after boot, it is
  a few thousand traps a second.

**Emulated crypto once the Pi is online.** With Ethernet up, the Pi took 350,000-557,000 crypto traps a second
from about 90 s after boot (3.7-5.5 million instructions a second), and the UI fell to 21-23 frames a second in
places while the window server's GL thread sat idle. QEMU reproduces it with the GENET model on QEMU's user network
(`WSGL_NET=1 scripts/test-wsgl.sh`): 200,000-330,000 traps a second for about eight minutes. Two reports say who:
- the kernel counts traps by process and prints the top three every 10 s, `pi: crypto traps by process:
  name[pid] N% (at <pc less the shared cache's slide>)`; `ipsw dyld a2s` names the address;
- boot-arg `tvpi_top=1` has libtvpi (in configd) print `top: name[pid] N%, ...`, the twelve processes that used the
  most CPU in the last 10 s, from `proc_pidinfo(PROC_PIDTASKINFO)`.

They were nsurlsessiond (a background download: AES-GCM, corecrypto's `Decrypt_Main_Loop`),
com.apple.StreamingUnzipService (CRC32 by PMULL in libz, SHA1) and STExtractionService (SHA1 and SHA256 of what is
unpacked), with mobileassetd, modelcatalogd and assetsd: tvOS fetching and unpacking assets as soon as it is online.
STExtractionService alone uses about one core for minutes. Stepping only through crypto and vector instructions, a
trap covered 8.9 instructions: in `AccelerateCrypto_ecb_AES_encrypt` each round is AESE, AESMC, then `ldr q4` of the
next round key, `add`, `cmp`, `b.lt`, so one AES block was ten traps.

The trap handler now **interprets** from the crypto instruction on (`ce_step`/`ce_run` in
`bcm2711_crypto_emu.h`): the integer, load/store, branch and vector instructions these loops use (the list is in the
header), until one it does not know, usually the function's RET, or 4,096 instructions. Anything else stops it with
nothing of that instruction done, and the thread goes on on the CPU from there; a load or store that faults stops
it the same way, so the fault is taken natively. Memory goes through `copyin`/`copyout`. AESMC/AESIMC now use
xtime only, and PMULL takes 4 bits at a time. `bcm2711_ce_run=1` goes back to the old stepping.

Checks (`tools/cryptoemu-test/run.sh`, on a Mac, which has the instructions):
- 126,000 random instructions of 42 forms, run in the interpreter and on the CPU (a JIT page, `stub.s`) from the
  same registers, flags, vector registers and memory: all the same after, 12,000 of them taken branches;
- with `CRYPTOEMU_DSC` (tvOS 26.4's libcorecrypto and libz, `ipsw dyld extract`), their own code, run whole from
  the first instruction to the RET on the CPU and in the interpreter, 300 random calls each: ECB AES encrypt and
  decrypt (10, 12 and 14 rounds, 1-13 blocks), SHA1 and SHA256 compress (0-8 blocks), and libz's CRC32 fold
  (16-1024 bytes): the same outputs. Of the 4,350 instructions in corecrypto's 30 crypto functions, 54 stop the
  interpreter: 39 RETs, 10 words of data, a BL, and `mov b1, v3[0]` in the AES key schedules.

In QEMU over the network, the same boot and settle time:

| | traps | instructions emulated | per trap |
|---|---|---|---|
| stepping (before) | 83.7 million | 742 million | 8.9 |
| interpreter | 0.82 million | 951 million | 1,164 |

No process died of a signal in either.

**The loops where the time goes are done at once** (24 December, `bcm2711_crypto_fast.h`). There are five: corecrypto's
AES-GCM in both directions (all of HTTPS), SHA1 and SHA256, and libz's CRC32. At the top of each loop only a few registers
still matter, so the kernel works out what they will hold after all but the last turn with ordinary C, and the interpreter
does the last turn. Apple's files stay as they are. A loop is known by a hash of all its instructions: another tvOS's
corecrypto would run as before, slower. At most 64 KB is done per trap. AESE and AESMC are now one step everywhere.

`tools/cryptoemu-test/run.sh` runs the functions whole, up to 200 KB at a time, three ways: on the Mac's CPU, in the
interpreter, and with these loops. Memory, results and registers are the same, also when a page of the data is missing
half-way. The speeds below are this Mac's, only good for comparing; the Pi's are not measured yet.

| | one by one | the loops at once |
|---|---|---|
| AES-128-GCM, 16 KB | 34 MB/s | 197 MB/s |
| SHA256, 4 KB | 49 MB/s | 262 MB/s |
| SHA1, 4 KB | 52 MB/s | 331 MB/s |
| CRC32, 4 KB | 182 MB/s | 1,966 MB/s |

The boot-arg `bcm2711_ce_run=2` turns the loops off, `=1` the whole interpreter.
In QEMU, online (`WSGL_NET=1 SETTLE=400 scripts/test-wsgl.sh`), tvOS fetched, checked and unpacked its assets with them.

Both caches are on (SCTLR_EL1 C and I). While the focus moved, the Pi drew 20-45 frames a second at this point (section 25 has the GPU's numbers); the kernel's
copy of each 1920x1080 frame took 10-11 ms at 600 MHz.

### USB-only boot: the image

Use the entire `build/usb-only/pi4-tvos-usb.img` on a single USB 3 stick of 32 GB or more. Imaging erases the stick.
Leave the microSD slot empty. Connect the stick directly to a blue port. A USB keyboard can go in any other port.
The loader uses `rd=sd0 usbroot=1`. The name `sd0` is reused for the Pi block device. The transport
is xHCI bulk-only SCSI instead of SDHCI. Only a directly attached SuperSpeed flash drive supporting
512-byte logical sectors and bulk-only transport is supported. There is no hotplug or UAS support.

The MBR has disk signature `RPUX`, a FAT32 partition at LBA 2048 and a 16 GiB HFSX partition at LBA
524288. The driver checks the marker, partition bounds and HFSX volume header before allowing writes.
If it stops, capture the `usbroot:` messages on HDMI or serial. To test the console without storage,
select `kernel=loader-console.img` in the FAT partition's config.txt.

To rebuild, run `scripts/build-kernel.sh`, then `scripts/build-usb-root.sh` on macOS. The latter
uses the two local raw images in `build/pi4-release/` as inputs and needs a fresh output filename.
The QEMU patch adds a system-bus xHCI device at the same MMIO address with `RPX_XHCI=1`.
Run `scripts/build-qemu.sh` and `scripts/test-usb-root.sh` to boot the image with a temporary
write overlay. The test uses `usbroot=2` and test entropy. It exercises the USB transport, partition
handling and filesystem, skipping the physical BCM2711 PCIe link and VL805 firmware initialization (which worked
on the first hardware boot). To update only the loader on a written stick, run `scripts/build-usb-root.sh
--boot-only` and copy `loader-usb.img` from `build/usb-only/boot-partition.img` to the stick's FAT partition.

### What a boot shows

The serial port has everything. The screen stays black through the loader, then shows XNU's log as the serial port gets
it (`screen_log_putc` in `pexpert/arm/pe_serial.c`; when it reaches the bottom it goes on from the top), until tvOS's
first frame. If the loader itself fails, its message (`loader: ...`) is on the screen and the green LED blinks twice a
second for good. The bring-up aids of the first boots (LED codes, the loader's blue console, the red status line, boot-arg
`tvpi_hold`) are gone; the waits between LED blinks were 3 s of every boot.

### Separate USB boot drive and microSD root

1. Keep a copy of the working USB console. To build a fresh local boot folder after building XNU,
   run `PI4_ROOT=tvos scripts/make-pi4-usb.sh --stage` and copy the contents of `build/pi4-boot/`
   to the root of a FAT32 USB stick. The default without `PI4_ROOT` is the console.
2. Use a separate microSD card in the Pi's own slot. The raw image is 17,179,869,184 bytes
   (16 GiB), larger than a nominal 16 GB card. Use a 32 GB card or larger. Stop any QEMU
   writer and detach the image from macOS before imaging. Write the image to the whole card,
   which erases its previous contents. The XNU driver for `sd0` talks to EMMC2 directly.
   This loader reads the card through the built-in slot.
3. With `kernel=loader-tvos.img` in `config.txt`, look for `sd0:`, `BSD root: sd0`, the HFS
   mount and launchd. Capture the serial log at 115200 8N1 for diagnostics after graphics take over.
   Switch back to `kernel=loader-console.img` for the known RAM-disk boot path.

For a CPU startup regression, check the loader CPU mask. A mask ending in `f` means all four
cores reached the loader. A mask ending in `d` means CPU 1 missed the handoff. If any core
is missing the loader publishes only CPU 0. Use `PI4_SINGLE_CORE=1` to force this mode.

With the patched QEMU and console root built, `scripts/test-pi4-cpus.sh` checks normal startup,
explicit CPU 0 mode and a test where CPU 1 never acknowledges. It uses a separate test loader
with deterministic entropy. Keep those images off physical devices.

`scripts/make-pi4-usb.sh /Volumes/NAME` fills a FAT32 (MBR) USB stick or SD card for a real Pi 4:
- the Pi firmware (`start4.elf`, `fixup4.dat`, the Pi 4 device tree and `disable-bt`, pinned to firmware revision
  2768f61);
- a `config.txt`: 64-bit, the loader at 0x80000, the device tree at 256 MiB, PL011 on GPIO 14/15, 720p on HDMI;
- two loaders, each also available with a `-1cpu.img` suffix:
  - **`loader-console.img`** (the default): XNU with the shell root in RAM. The root is 12 MiB, not 16, because the
    loader and its payload must end below the kernel at 32 MiB and the kernel is 17 MiB.
  - **`loader-tvos.img`**: XNU with tvOS's root on an SD card in the Pi's slot. The card holds `build/sd/tvos.img`.
    It has no FAT partition, so the Pi still boots from the USB drive. The kernel reads the card through EMMC2
    (`sdhci=0xfe340000`, `sd_dma=0`).

All hardware builds use the real RNG200 (`TEST_ENTROPY=0`), `-v` for the kernel log on HDMI,
and `vnet=0`. QEMU uses a different SD controller at 0xfe300000. The microSD root (EMMC2 clocking and PIO reads)
has not run on the Pi yet; the USB-only image above is the tested path.

## 23. The Home screen apps

The Home screen showed Photos and Settings only. HeadBoard's default layout
(`HeadBoardHome.framework/DefaultOrder.plist`) names 13 apps. TVMovies and TVShows aren't in the 23L243 IPSW, which
leaves 11. All 11 are there now.

**LaunchServices knew 7 of the 54 apps in /Applications.** lsd builds its database through InstalledContentLibrary:
`MIFilesystemScanner`, then `-[MILaunchServicesDatabaseGatherer scanExecutableBundle:...]`, then
`+entryForBundle:inContainer:forPersona:withError:`. For an app that needs a data container, that asks
`-[MIDaemonConfiguration deviceHasPersonas]`. The answer is YES, so containers are made only for the personas that
`MIUserManagement` reports. This kernel has none, so every such app got nil, and no error: "Scanned 5 apps in
/Applications". The 7 that remained (HeadBoard, PineBoard, PreBoard, TVDisplayAssistant, TVPhotos, TVSettings,
purplebuddy) need no container.
- **Fix: libtvpi answers `deviceHasPersonas` with NO in lsd and installd.** installd is now in the kernel's
  `EXEC_INJECT_DEFAULT`. lsd then registers 54 apps.
- lsd keeps its database in its system container, at `Library/Caches/{,SystemDataOnly-}com.apple.LaunchServices-*.csstore`.
  The directories are mode 000, and macOS enforces that on the mounted image too: chmod `Library`, then `Caches`.
  `prepare-tvos-root.sh` removes a saved database that lacks the Music app, and lsd rebuilds it at the next boot in a
  few seconds under HVF.

**PineBoard's own filters** (`PBAppInfoController`: shown means `isEnabled && !isHidden`):
- `-[PBAppInfoPolicy isApplicationEnabled:reasons:]` enables only the apps that Apple's provisioning list
  (`PBProgrammingGuide`, downloaded) names, apart from Settings, Photos, Computers and Xcode Previews.
  `EnforceProvisioningOnSystemApps=NO` in com.apple.PineBoard turns that off. `TVAppEnabledOverride=YES` enables the
  TV app. `prepare-tvos-root.sh` writes both.
- `_queue_updateNotSupportedApplications` drops FaceTime on an Apple TV HD, which is the identity used here
  (AppleTV5,3). libtvpi takes it back out of `_queue_notSupportedBundleIdentifiers`.
- `TVPI_APPS_TRACE=1` (with `exec_env=PineBoard:...`) logs each app's enabled and hidden flags and their reasons.
  After 60 s it also logs what LaunchServices and FrontBoard list.

**What the apps do** (HVF, `NET=1`; offline, PineBoard refuses most of them with "You're not connected to the
Internet"):

| App | Result |
| --- | --- |
| Settings | works |
| Photos, Fitness | the iCloud "Sign In" screen |
| Computers | "Connection Error" (Home Sharing needs an Apple Account) |
| App Store, TV, Arcade, Music | a spinner, forever |
| Podcasts, Search | a black screen (not looked at; probably the same as the store apps) |
| FaceTime | goes back to the Home screen at once |

- **The store apps wait on FairPlay.** A stack sample (`ustacks=AppStore ustacks_at=240`) shows the App Store's
  worker thread in a MIG call (id 1203) from AppleMediaServicesKitInternal's obfuscated FairPlay code. The call never
  gets a reply, and the App Store makes no network requests at all. fairplayd needs Apple's FairPlay hardware.
  `MiniFairPlay` has nothing behind it, so this is where those apps stop.
- **FaceTime** on tvOS only picks an iPhone or iPad as the camera (Continuity Camera). Its log says
  "AVContinuityDevicePickerViewController is not available for this hardware", and DeviceDiscoveryUI's people picker
  says the same. Then the app goes to the background. With no Bluetooth or AWDL, there's no camera to find anyway.
- An app's log reaches the console with
  `exec_env=NAME:DYLD_INSERT_LIBRARIES=/usr/local/lib/libtvpi.dylib;OS_ACTIVITY_DT_MODE=YES`. libtvpi points a
  stderr that goes to /dev/null at /dev/console. Apps started by RunningBoard have no stderr otherwise.

**Two QEMU problems along the way:**
- Under HVF, QEMU crashed (SIGSEGV in `bitmap_set_atomic`) when an app was opened. A write fault on RAM with dirty
  logging marked `page_size` bytes from the faulting address rather than from the start of its page. Next to the end
  of RAM, where raspi4b keeps the framebuffer, that ran into a dirty-bitmap block that doesn't exist.
  `patches/qemu-hvf-dirty.patch` fixes it; `build-qemu.sh` applies it.
- `qemu-run.sh` sent `screendump` and `quit` to its monitor socket even after its QEMU had gone. By then the socket
  could belong to the next QEMU in the same output directory, which then quit a few seconds into boot.

`boot-tvos.sh` now also takes `TVOS_IMG` (another image, such as an APFS clone made with `cp -c`) and `QEMU_OUT`
(another output directory), so a second QEMU can run next to the first.

## 24. An app of our own: HelloTV

`userland/hello` holds a tvOS app: Objective-C and UIKit with the scene lifecycle, built with the Xcode tvOS SDK. It
shows "Hello, world" and a button that counts its presses. `prepare-tvos-root.sh` builds it with
`userland/hello/build.sh` and copies it to `/Applications/HelloTV.app` (`HELLO=0` leaves it out), so
`update-tvos-sd.sh` installs it. It is on the Home screen, in first place, with its icon and Top Shelf image. It
opens, takes focus and the select key, and Home returns from it.

What it took, besides the persona fix of section 23 (which any app with a data container needs):
- **Signing:** ad hoc (`codesign -s -`), as for libtvpi. The kernel's AMFI stand-in takes ad-hoc code as platform
  code, so it needs no provisioning profile and no entitlements.
- **Being shown:** a bundle ID outside `com.apple` is enabled once `EnforceProvisioningOnSystemApps` is off. An app
  that isn't in `DefaultOrder.plist` goes to the front of the Home screen.
- **The icon:** tvOS takes a layered image stack, not a PNG. `userland/common/make-icon.swift` draws the
  layers and the Top Shelf images from the app's `icon.swift`. `userland/common/build-app.sh` lays out the `.brandassets` catalog, and `actool` compiles `Assets.car` and
  the `CFBundleIcons` keys of `Info.plist`.
- **LaunchServices:** lsd doesn't notice a new app in `/Applications`. `prepare-tvos-root.sh` also removes a saved
  database that lacks the bundle ID of one of our apps, and lsd registers 55 apps at the next boot.
- **Its log:** `exec_env=HelloTV:DYLD_INSERT_LIBRARIES=/usr/local/lib/libtvpi.dylib;OS_ACTIVITY_DT_MODE=YES` puts
  its `NSLog` lines on the serial console.

Another app goes the same way: a directory like `userland/hello`, whose `build.sh` sets a few variables and sources
`userland/common/build-app.sh`, and an entry in `userland/apps.sh`. Apps installed the App Store way (installd, `/var/containers/Bundle`)
were not tried.

#### DebugTV and TubeTV

Both were tried in QEMU with HVF and its GENET network, not yet on a Pi.

- **Presses.** An arrow or Return from a keyboard comes to an app as `UIPressType` 2000 + its HID usage (Up is 2082), not
  as the remote's types; `userland/common/press.h` maps them. Escape and the port's Home key both come as Menu (5).
  Keys from the serial console are 30 ms taps; a USB keyboard's are held as long as they are. TubeTV gives Menu to the page as Back, and
  leaves at three quick presses.
- **DebugTV** reads the SoC's temperature, clock and throttle flags from `kern.tvpi_board`, a string that the kernel's
  performance report (`bcm_usb_kbd.h`) fills. A kernel without it: the page says so.
- **TubeTV** is `youtube.com/tv` in a `WKWebView`. The SDK for tvOS has no WebKit but the system does, so the app loads
  it with `dlopen` and declares what it uses. YouTube serves the television page only to a television's User-Agent
  (`TUBE_UA`; `TUBE_URL` for another page).
- **Media Source, added by the app.** This WebKit (8624.1.16.13.2) has none: the classes aren't in it, and the preference
  changes nothing. YouTube's player needs it, and without it said "This video format is not supported" for 4 videos of 5.
  - `web/mse.js` gives the page `MediaSource`, `SourceBuffer` and `mediaCapabilities`, and answers for a `<video>` that has
    a MediaSource (time, buffered, readyState, events).
  - `mse.m` gets what the page appends as messages. `fmp4.h` takes the fragments apart, as soon as a sample's bytes are
    there. The samples go to an `AVSampleBufferDisplayLayer` and an `AVSampleBufferAudioRenderer` on one
    `AVSampleBufferRenderSynchronizer`, whose clock is the film's time.
  - The layer is under the web view, which is see-through there, so the HVS shows the film (section 25, "Films").
  - H.264 and AAC only, to 720p at 30 frames a second: the processor decodes. `TUBE_MAX_HEIGHT` and `TUBE_MAX_FPS` change
    that. In QEMU on the Mac's cores decoding takes 8% of one; not measured on a Pi yet.
  - Played samples are thrown away when 72 MB are kept; at 96 MB the page is told that it is full.
- **The clock.** A Pi has none: until the network has set the time it is 1970 and every certificate is invalid. The app then
  waits and tries again.
- **Tests.** `userland/youtube/tests/run.sh` on the Mac (20 s): the parser against ffprobe, and `player.html` (28 checks: small
  pieces, waiting, another size, seeks, removal, the end); `MSE=native tests/run.sh` uses WebKit's own, to
  compare (it differs in 6: it plays more formats, and tells the size and "waiting" at other moments). `scripts/test-youtube.sh` does the same page in tvOS in QEMU (80 s), `LEAVE=1` leaves the app
  while a film plays and comes back, `GL=software` draws with OpenGL ES; all PASS on 2026-12-25. With `URL=` YouTube's own
  page was played as a guest for a minute (720p, 30 a second). One film of 2005 with 15 frames a second is refused by the page
  with WebKit's own Media Source too.
- **Protected videos** (2026-12-28, first seen on the Pi). "This video format is not supported" with Media Source there: the
  page's answer to `/player` had 35 formats for that video, all with `drmFamilies` WIDEVINE and PLAYREADY, so nothing is left
  to play; WebKit's own Media Source on the Mac is refused as well. Five other videos came without protection and played. The
  same video on `www.youtube.com/watch` with a desktop browser's User-Agent has no protected format and plays with `mse.js`.
- **JavaScript** runs in WebKit's interpreter, without the JIT, so expect the page to be slow on a Pi (not measured).

#### JellyTV and FilesTV

Both are built from `userland/common/kit.m` (keyboard, sign-in form, keychain) and `player.m` (AVPlayer with controls for a
remote without a touch surface). `userland/files/tests/run.sh` and `userland/jellyfin/tests/run.sh` build the network parts
for the Mac, to try them against a server without tvOS.

- **A seek with a tolerance ends `mediaplaybackd`.** With a sound track in the file, `seekToTime:` (any tolerance but zero)
  stops the picture, and about 12 s later the daemon's watchdog ends it (signal 5), the player failing with
  AVFoundation -11819. Its thread waits in `FigPlaybackBossSnapTimeToIFrameWithRange` for a synchronous XPC reply from
  another process. The reason for that isn't known. An exact seek (tolerance zero) doesn't go there and works. HLS and
  files without sound aren't affected.
- **Music ended as it started** while the port had no sound: an item with only sound runs to its end at once when the
  audio route has no output; a film keeps its time. With section 27 music plays. (The seek above wasn't tried again.)
- **Keychain:** an ad-hoc signed app gets -34018 until it has `application-identifier` and `keychain-access-groups`
  entitlements; `build-app.sh` now signs every app with its bundle identifier there.
- **UIKit:** `UINavigationBarAppearance` ends the app on tvOS (`setBackgroundImage:` works). System buttons keep a stale
  picture of what is behind them, or are white on white, so ours draw their own (`plain_button`).
- **SMB:** libsmb2 is built without CommonCrypto. Its own AES in C does encrypted shares: the Pi 4 has no AES
  instructions, and each one in Apple's code would be a trap (section 22).
- **Names:** Bonjour may shorten a server's name and add a number, and the plain name often isn't in DNS; `find.m` looks
  for a server that announces a name like the one asked for.
- **Jellyfin's streams** hold one sound track and at most one subtitle, and the server only heeds the choice if the
  request also has the `MediaSourceId`. So another track is another stream, from the same position. By default the server keeps no
  position for anything under 5 minutes.

## 25. The Pi 4's GPU

tvOS drew the Home screen on the CPU because nothing drove the Pi 4's GPU, a Broadcom V3D 4.2 ("VideoCore VI"). Since
12 December the GPU draws it, on the real board. The way there is OpenGL ES and not Metal: Mesa has an OpenGL ES driver for this GPU, while a Metal device is a whole
Metal implementation with a compiler from Apple's AIR (HakiOS has one, written for the Adreno).

| Piece | What it is | State |
|---|---|---|
| Kernel driver | `iokit/Kernel/MiniV3D.cpp`, after Linux's `drivers/gpu/drm/v3d` | works on the Pi |
| A stand-in for libdrm | `userland/mesa/tvpi-drm`: Mesa's Linux requests as IOKit calls | works on the Pi |
| Mesa `v3d` | Mesa 25.0.7's driver for this GPU, built for tvOS (`scripts/build-mesa.sh`) | works on the Pi |
| A test | `userland/mesa/gltest`: draws with OpenGL ES and checks pixels | 21 of 21 pixels right on the Pi |
| EAGL | `userland/eagl`: HakiOS's `eagl.c`, CoreAnimation's OpenGL ES calls to Mesa | works on the Pi |
| The window server on OpenGL ES | `userland/eagl/window_server.c`: QuartzCore changed inside backboardd (below) | works on the Pi, with the boot-arg `exec_env=backboardd:TVPI_GL=1` |
| The frame into the display's surface | an IOSurface's pixels as a buffer of the V3D's (`MiniV3D`, Mesa, EAGL) | works on the Pi |
| The display | a 1080p framebuffer in pages that the firmware flips between; each frame copied once, not scaled | works on the Pi; the fallback for the next one |
| The frame without any copy | the display's IOSurface shown by the HVS itself (below) | works on the Pi |

#### What tvOS 26.4's CoreAnimation can still do with OpenGL ES

Read off QuartzCore 1195.9 from the shared cache (`ipsw dyld extract`, `llvm-objdump`):

- The OpenGL ES renderer is still there: `CA::OGL::GLESContext` is a full `CA::OGL::Context`, with the window
  server's own entries (`make_buffer_current(CA::WindowServer::Surface*)`, `release_display_surface`,
  `create_surface_from_iosurface`). It draws through the table that `-[EAGLContext getMacroContextPrivate]`
  returns, and the two offsets looked at (`glFinish` 0x2d0, `glGetString` 0x3b0) are the ones in HakiOS's
  `eagl_slots.txt` for iOS 16.5. The system still has `OpenGLES.framework`.
- The window server no longer asks for it. `CA::WindowServer::AccelServer::renderer()` calls
  `CAMetalContextCreate` and `CA::OGL::new_metal_context` and nothing else; with no Metal device it has no
  renderer and `render_update` goes to the software path, which is what the Pi did until then. The static
  `gles_new_context` is only reached from `CARenderOGLNew` (`+[CARenderer rendererWithEAGLContext:options:]`).
  In iOS 16.5, which HakiOS's EAGL was written for, the window server fell back to OpenGL ES by itself.

So EAGL alone does not put the Home screen on the GPU here: the window server has to be made to build its
renderer on a `GLESContext`.

#### The window server on OpenGL ES

`libtvpi-gl.dylib` (`userland/eagl`), which libtvpi loads into backboardd when the boot-args have
`exec_env=backboardd:TVPI_GL=1` (Mesa's `v3d`) or `TVPI_GL=software` (Mesa's software driver). Without that
nothing changes: CoreAnimation's own software renderer draws, as before.

- `eagl.c` is HakiOS's (APSL 2.0): it stands behind `OpenGLES.framework`'s `EAGLContext`, and hands
  CoreAnimation's calls (through the table of `getMacroContextPrivate`, `eagl_slots.txt`) to Mesa. An IOSurface
  that CoreAnimation draws with is a texture filled from it when it has changed. The one it draws into (the
  display's) is drawn into a texture of Mesa's own and copied into the surface's memory by the GPU when the frame
  ends (below); with the software driver it is read back by the CPU.
- `window_server.c` changes QuartzCore in backboardd's memory. Each change is made only if every instruction it
  replaces is the one tvOS 26.4 (23L243) has there.
  1. `AccelServer::renderer()` goes on without a Metal context and calls a function of ours where it called
     `new_metal_context`; ours makes an `EAGLContext` and hands it to `gles_new_context`.
  2. Nothing had used the OpenGL ES context for the display in a long time, and it had fallen behind:
     `CA::OGL::Context::push_surface()` insists that a surface is in the context's list
     (`track_surface()`), and `GLESContext::make_buffer_current()` never puts the display's surface there (the
     Metal context does). backboardd stopped on that assertion (`found != slist->end ()`) with the first frame.
     The surface is put in the list, taken out again in `release_display_surface()`, and
     `create_surface_from_iosurface()` gets the same.
- CoreAnimation's OpenGL ES shaders have a mistake of their own in this release: the one for a corner's mask
  (`supercircleImage`) uses the uniform `coord_arg` and doesn't declare it, so every rounded corner was a white
  square. `eagl.c` declares it.

`scripts/test-wsgl.sh` boots the USB image in QEMU with `TVPI_GL=software`. The Home screen comes up, the
keyboard moves the focus, backboardd starts once. Against the same two pictures from CoreAnimation's software
renderer (`scripts/test-usb-keyboard.sh`): with the Apple TV app in focus, 99.94% of the pixels are within 8 of
255; on the first screen 85% are, and the rest is the strip of apps' backdrop and the clock's, which the OpenGL
ES renderer draws see-through where the software renderer draws them black.

This shows that the path from CoreAnimation to Mesa is whole. It says nothing about speed: Mesa's software
driver under QEMU takes over a second a frame.

The target is 1080p at 60 frames a second, drawn by the GPU. The V3D cannot fill a 4K screen 60 times a second;
the display hardware (the HVS) can scale 1080p to 4K for free.

**What decides who draws.** `TVPI_GL` in backboardd's environment (`exec_env=backboardd:TVPI_GL=...`):

| `TVPI_GL` | |
|---|---|
| `1` | Mesa's `v3d`. The software renderer draws until the kernel has the `MiniV3D` service, and stays if a test picture comes out wrong (below) |
| `force` | `v3d` without the test picture (QEMU's V3D model draws nothing; the jobs still run) |
| `software` | Mesa's software driver |
| `0`, or not set | CoreAnimation's software renderer, as before |

- **A look before the hand-over.** Before the window server gets the context, `window_server.c` clears a 64x64
  texture to one colour and a corner of it to another and reads two pixels back. Wrong pixels (a GPU that draws
  nothing, or something else): the software renderer stays. Then the same into an IOSurface's own memory, read
  there by the CPU, twice, so that the second reading is of memory the CPU has read before. Wrong there:
  OpenGL ES stays, and frames are read back into their surfaces by the CPU.
- **A window server that dies.** libtvpi counts in `/private/var/tmp/tvpi-gl.tries` how often backboardd was
  started with OpenGL ES in this boot (the kernel's `kern.bootsessionuuid` tells one boot from the next). The
  third start is without it.
- **From the serial console.** The key `G` starts backboardd again without OpenGL ES, `g` with it (libtvpi
  writes the word for this boot into `/private/var/tmp/tvpi-gl.mode` and ends backboardd; launchd starts it
  again). On a Pi the two can be told apart without another boot.
- `TVPI_GL_AFTER=N`: the context is not made before the window server has asked N times (to see the software
  renderer hand over while frames are being drawn).

#### The frame into the display's surface

The V3D writes memory through its own MMU, any page. So the frame need not be read back:

- **Kernel.** `MiniV3D`'s selector 0xe2 makes a buffer of an IOSurface's pixels: the same pages (the ones after
  the surface's page of shared state), held for as long as the buffer is. Only a surface of memory of its own,
  in one plane. Those pages are cached by the CPU, unlike the V3D's own buffers. What the cache holds of them is
  written back and forgotten when the buffer is made. Every job that names the buffer is noted in the surface
  (`drawn`), and whoever reads the pixels afterwards waits for that job and has the cache forget them again:
  `IOSurfaceLock`, and the display's driver before it copies a frame (`MiniIOSurfaceSyncForCPU`).
- **libdrm's stand-in.** Linux's "open the buffer of this name" (`DRM_IOCTL_GEM_OPEN`) with the surface's ID as
  the name.
- **Mesa.** OSMesa has no EGL. `glEGLImageTargetTexture2DOES` given an IOSurface's ID makes the texture of that
  buffer, in rows (`DRM_FORMAT_MOD_LINEAR`), as Linux's v3d takes a display's buffer.
- **EAGL.** Only a texture that is drawn into becomes its surface's memory. The V3D samples tiled textures alone,
  and Mesa would make a tiled copy of a texture in rows again before every draw that uses it (`glshare=1` in the
  boot-args: do it all the same).

`tvpi-gltest` draws into an IOSurface of the screen's size this way, reads it by the CPU, and times the copy of a
frame into it. In QEMU the jobs run and the pixels stay zero, since the model draws nothing.

#### The display

The loader used to ask the firmware for a 1280x720 framebuffer, and the kernel scaled every 1080p frame down to
it with the CPU. Now:

- The loader asks for 1920x1080, three pages of it one under the other (a "virtual" framebuffer 3240 rows tall,
  of which the firmware shows the part at the "virtual offset"), then two, then one, whatever the firmware gives.
  `/chosen/framebuffer-pages` tells the kernel. `config.txt` sets the HDMI mode to 1080p60 (`hdmi_mode=16`);
  the two lines for 3840x2160 at 60 Hz are in it as comments, and the firmware's scaler then stretches the same
  framebuffer.
- `MiniIOMobileFramebuffer` draws a frame into a page that is not shown, 1:1, and tells the firmware to show
  that page (property 0x00048009, as Linux's `bcm2708_fb` pans). If the firmware's answer is not the offset
  asked for, the frame is put into the first page and flipping is over (`fb_flip=0`: never begun). The line
  `flipping: the firmware was told N times which page to show: N us each` says what a flip costs.
- At its start the driver reads the HVS's registers and the display lists the firmware wrote (`HVS:` lines),
  and says where in a list the framebuffer's address is.

#### The frame without any copy: HVS scanout

On a Pi 4 the firmware's list for its framebuffer was list 1, at word 1636 of the HVS's list memory:

    4800d807 00000000 4000fff0 04380780 040c0000 fd2f9000 fda91600 00001e00   80000000

One plane of 8 words (control word: valid, 8 words long, unscaled, RGBA8888), its size in word 3 (1080 << 16 |
1920), the address of its pixels in word 5 (a bus address: the physical address below 1 GB with 0xc0000000 over it),
the HVS's own context for it in word 6 (the address it is fetching from), the pitch in word 7; then the word that ends
the list. Linux's vc4 driver flips a page by writing word 5 (`vc4_plane_async_set_fb`), and the HVS takes the new
address at the next frame. With `fb_hvs=1` (the default) the kernel does the same:

- `hvsFind` finds the plane whose address is the first page's, with the panel's size and pitch.
- Every frame is shown by writing its address there: the driver's own pages, and the window server's frames.
  CoreAnimation's frames for the display (the IOSurfaces it asks for in the region `PurpleGfxMem`) are made in one
  piece below 1 GB (`MiniIOSurfaceSetScanoutBelow`; 4 pieces of 8 MB put aside at start). A frame that is one such
  surface over the whole screen is shown as it is: the GPU draws it, the HVS fetches it, and nothing copies it
  (`flipping: N frames shown by address, N of them the window server's surfaces as they are (scanout)`).
  A surface the processor drew (the software renderer) is written back from its cache first.
- A flip is taken when the plane's context word is inside the new frame. Until then the surface on the screen
  stays held, and GPU work that would draw into it waits.
- Before each write the list is checked: the same list, the same plane, and the address written last. If the
  firmware has changed it (`THE DISPLAY LIST CHANGED`), the HVS is no longer written, the firmware is told which
  page to show again, and frames are copied, as before.
- `fb_hvs=0`: flips through the firmware, frames copied. `fb_scanout=0`: the HVS shows the pages, frames copied.

`patches/qemu-pi4-hvs.patch` models what this needs: registers and list memory, the firmware's list as above
(written again when the mailbox changes the framebuffer), and at every refresh the plane's address latched and shown
on QEMU's screen, its context word set inside that frame. A screenshot is then of what the HVS fetches.
`RPX_HVS_REWRITE_S=N` has the "firmware" write its list somewhere else after N seconds, to test the way back.

#### Films, shown by the HVS

A film's pictures reach the display driver as they left the decoder: a swap with two layers, the window server's frame
(see-through where the film is) and under it a surface of two planes, `420v` or for 10 bits `x420`. The processor would
have to convert, scale and blend 2 million pixels 24 to 60 times a second; the HVS does all of it while it reads them.

- A picture from the Pi's HEVC decoder is shown from where the decoder wrote it
  ([below](#pictures-shown-where-they-were-decoded)). Any other the driver (`filmOf`, `filmCopy`, `filmShow`) copies into one
  of three buffers of its own below 1 GB. Then it writes a list of two planes and an end into the list memory above the firmware's, and points the channel at it. After
  the film, or when a swap has more in it than that, the channel goes back to the firmware's list.
- `BCM2711Film.h` makes the words: YCbCr in rows for 8 bits, in columns of 128 bytes (three 10-bit samples a word) for 10;
  the conversion (BT.709 above 576 lines, else BT.601), the scaler's filter, its line memory. A 4K picture
  on a 1080p screen is made smaller by the HVS too. If the HVS turns out too slow for that, the driver sees it and halves the
  pictures as it copies them from then on.
- CoreAnimation takes 1920x1200 as the largest layer of a display that names no limit, and sends anything larger through
  Apple's memory scaler, which isn't there: `backboardd` died at the first 4K picture. The driver now says 4096
  (`IOMFBMaxSrcPixels`).
- `fb_film=0`: films drawn by the processor (`drawYUV`), as is one the HVS can't show.
- The `films:` lines on the console: the list, and every 10 s the pictures copied and what a copy took. `THE HVS CAME TOO
  LATE` there would mean the HVS could not fetch the list's pixels in time.

`tools/hvsfilm/run.sh` checks the lists on the Mac in a second, with the QEMU model of these planes
(`patches/qemu-pi4-film.patch`). `scripts/test-video.sh` plays the Debug app's films in tvOS: every decoded frame against
ffmpeg's by its CRC, and pictures of the screen against ffmpeg's frames. Decoders seen working in QEMU, in Apple's
software: H.264, HEVC (8 and 10 bits, to 4K). There is one for AV1 too, which nobody has tried.

#### 4K output

With two lines in `config.txt` the Pi sends 3840x2160 at 60 Hz: `hdmi_enable_4kp60=1` and `hdmi_mode=97` in place of 16.
`scripts/build-usb-root.sh` writes such a file, `build/usb-only/config-4k.txt`, beside the normal one. It works in QEMU
(24 December 2026) and is untested on a Pi: the TV there says 4K at 60 Hz only in half the colours (4:2:0), probably with its "Input
Signal Plus" setting off.

- **tvOS still draws 1920x1080**, which is what this GPU can do 60 times a second. The firmware's plane makes that larger, and
  the kernel now also finds a plane that is scaled (`hvsFind`), so pages are flipped as before.
- **Films get all of the TV's pixels**, with the interface over them made larger. A 4K film is shown pixel for pixel.
- As it starts, the kernel reads what the TV says of itself (EDID, by the firmware; `BCM2711Screen.h`) and logs a line:
  `screen: 'NAME', likes ... 4K at 60 Hz: yes`. **Look for that `yes` with the normal `config.txt` before using the other.**
  Many TVs want an "enhanced" or "UHD colour" setting on for the HDMI port first.
- 4K at 60 Hz needs the port next to USB-C and a cable for 18 Gb/s.
- What QEMU can't tell: how the real firmware writes its list at 4K. If the kernel does not recognise it, the firmware flips
  the pages and films are drawn by the processor; the `HVS:` lines then hold the list.

`RPX_HVS_SCREEN=3840x2160 scripts/test-video.sh` tests it (`patches/qemu-pi4-screen.patch`; `RPX_EDID=FILE`: the TV's description).

### The kernel driver

`MiniV3D.cpp` starts 20 s after IOKit (`v3d_wait=N`) and writes `v3d:` lines to the console, one before each step.
`v3d=0` leaves the GPU alone.

1. **Power.** As Linux's `bcm2835_asb_power_on()` does on the BCM2711:
   - the V3D's clock in the clock manager (`CM_V3DCTL` at 0xfe101038), and the firmware asked for it at its maximum
     rate (clock 5);
   - the reset bit in the power manager (`PM_GRAFX` bit 6 at 0xfe10010c);
   - the two bridges to the system bus (0xfec11008 and 0xfec1100c): clear the stop request, wait for the
     acknowledgement to drop.
2. **Ident.** The hub at 0xfec00000 and core 0 at 0xfec04000. The driver goes on only for a V3D 4.2 with one core,
   a TFU and an MMU.
3. **The MMU.** The V3D reaches memory only through its own MMU: one table of 4 KiB pages for its 4 GiB of
   addresses, 4 MiB in one piece. An entry is the physical page number with bit 28 (valid) and bit 29 (writable).
   Every program's buffers are in the one table, as with Linux.
4. **The interrupt.** SPI 74. The handler has the interrupt controller keep the line quiet and wakes the driver's
   thread, which reads the status registers and lets the line through again before it next waits. The thread also
   looks every 250 microseconds (`v3d_poll_us=N`, or `v3d_poll_ms=N`), so a missing interrupt costs time and not
   correctness. `v3d_irq=0` leaves the interrupt out.
5. **Two TFU jobs.** The TFU (texture formatting unit) copies an image from one memory layout to another. The test
   copies a 64x64 and a 1920x1080 image from rows into UIF, the tiled layout of textures and render targets, and
   looks for every pixel where Mesa's layout code (`v3d_tiling.c`) puts it. It also reports the megapixels a second.
   The buffers and the jobs are made as a program's are.
6. **The service.** `MiniV3D`, only if all of the above worked. Its last line is `v3d: PASS` or `v3d: FAIL`.

What the service offers is Linux's v3d interface (`include/uapi/drm/v3d_drm.h`). A request's number is the selector
of the user client's call, and its structure the call's.

- **Buffers.** Pages from anywhere, wired, with a V3D address (a multiple of 128 KiB) for as long as they exist. A
  program maps one as the client memory whose type is the buffer's handle. The CPU doesn't cache them
  (write-combined, as Linux has them), because the V3D doesn't see the CPU's caches. A new buffer's zeroes are
  pushed out of the cache first. A freed buffer that no program still maps goes into a pool, with its memory, its
  kernel mapping and its V3D address kept, and the next buffer asked for of the same size is that one, zeroed
  again. Mesa frees a buffer it has not used for a second and asks for one again a moment later, and a new one
  cost about 3 ms (pages found, wired and zeroed, mapped, the V3D's page table written), up to 100 ms. The pool
  holds at most 64 MB, and nothing in it longer than 5 seconds.
- **Jobs.** One queue for all programs, run in order by one thread: control lists (the binner if there is a list
  for it, then the renderer) or a TFU job. A binner that runs out of memory gets 256 KiB more, kept until the
  renderer has read it. A job that makes no progress for half a second is given up and the V3D is reset: off, on,
  and its registers set up again.
- **Syncobjs.** A syncobj holds the number of the job that named it as its `out_sync`. Jobs end in order, so
  waiting for a job is waiting for the count of jobs done to reach its number.
- **Not offered:** compute jobs, performance counters, several syncobjs to a job, jobs for the CPU. Mesa then
  offers OpenGL ES 3.0 and not 3.1.

Every ten seconds that jobs ran, the driver writes a line with their count, the time the binner and the renderer
took, and how often its thread was woken by the interrupt and by time (`v3d_quiet=1`: no such lines).

### Mesa

`scripts/build-mesa.sh` builds Mesa 25.0.7 for tvOS: `libOSMesa.8.dylib` with the software driver (softpipe) and
`v3d`. `userland/mesa/v3d-darwin.patch` is what Mesa needs changed:

- `v3d` builds on Darwin and maps its buffers through the stand-in for libdrm;
- OSMesa makes its screen from `v3d` if the kernel has the `MiniV3D` service (`OSMESA_SOFTWARE=1`: never);
- OSMesa takes an OpenGL ES profile (`OSMESA_ES_PROFILE`);
- OSMesa makes a texture of an IOSurface (`glEGLImageTargetTexture2DOES` with the surface's ID).

`userland/mesa/tvpi-drm` is the stand-in for libdrm. IOKit has no public framework in the tvOS SDK, so its calls are
looked up in the device's copy at run time. A "sync file" is a descriptor of `/dev/null` with a job's number
remembered beside it.

Mesa is built with its shader cache (`-Dshader-cache=enabled`). v3d names its cache by an ELF build-id, which a
Mach-O library doesn't have; `v3d-darwin.patch` falls back to the library's file time, as Mesa's other drivers do.
EAGL and the test set `MESA_SHADER_CACHE_DIR` to `/private/var/tmp/mesa-shaders-<uid>`, so compiled shaders last from
boot to boot and only the first boot after a new Mesa compiles them. The test calls `sync()` after its run, because
a Pi is usually switched off without a shutdown. The `hakios-gl: frame` lines also give the time spent inside GL
calls and the longest call (`glslow=US` logs every call longer than that).

`tvpi-gltest` (`userland/mesa/gltest`) draws a cleared target, a triangle, a blended and a depth-tested square, a
texture and its mipmaps, reads 15 pixels back and says what they are (`gltest:` lines). Then it times frames of
1920x1080, and draws into an IOSurface (6 more pixels, read from the surface's memory). libtvpi starts it once after each boot, from inside configd. `scripts/install-gl.sh` puts Mesa, the test
and libtvpi into a tvOS root that exists already (a disk image, or the USB stick's volume).

### Where a frame's time went, and what was taken out

`glprof=1` starts a sampling profiler in the window server (`userland/eagl/glprof.c`). Every millisecond it stops the
thread that last called into GL, walks its frame pointers, and lets it go on. Every 15 seconds it writes `glprof:`
lines: the share of samples inside GL calls, the functions most often on top (`self`) and anywhere on the stack
(`total`), and the stacks inside GL seen most. Mesa's functions are named from `/usr/local/lib/libOSMesa.8.syms`, which
`build-mesa.sh` writes from the unstripped library. `WSGL_MOVES=N scripts/test-wsgl.sh` moves the focus N times, so
that the profile is of frames while moving.

In QEMU, with the V3D driver, moving the focus, the profile showed:

- **The window server waited for the GPU at every frame's end** (31% of its time): EAGL called `glFinish`, and its lock
  of the frame's surface waited for the V3D too. The display now waits for a frame's GPU job itself, in its presenter
  thread, a frame behind the window server (`flipShowSurface`; "frames' GPU jobs waited for" in the `flipping:` lines),
  and EAGL's locks pass `kIOSurfaceLockAvoidSync`. `glFinishObjectAPPLE` became a flush.
- **Mesa asked the kernel whether a buffer was idle** before mapping one and before reusing one from its cache, about
  1,500 times a second (`WAIT_BO`, 50-90 us each on the Pi). The kernel now publishes the count of jobs done in a page
  that programs map read-only, and returns each job's number from `SUBMIT_CL`/`SUBMIT_TFU`. The libdrm stand-in
  remembers which job last named each handle and answers without a call when the buffer is idle (`WAIT_BO answered
  here` in its stats).
- **Buffers made and freed constantly**: the kernel's pool of freed V3D buffers (above).
- **The checksum of IOSurfaces drawn by others** (`surface_changed`) now adds up four words side by side.

On the Pi, one more cost was out of sight in QEMU: **the serial console**. A thread that printed waited for the UART
(87 us a character at 115200), and the window server, the display's presenter and the V3D's thread all print. A
summary of GL calls (about 900 characters) stopped the window server for 80 ms, five frames. The console ring (16 KB)
is now drained by a thread call of its own (`osfmk/console/serial_console.c`; `cons_sync=1`: as before), and a writer
waits only when the ring is full. Before a panic's own lines, what is still in the ring is written out.

**New V3D buffers.** On the Pi a new buffer took 7.2 ms on average and up to 32 ms (about 2 MB each), and the pool
missed often: it held 135 buffers, 64 MB, of other sizes. In `bufferMake` and `mmuMap` (MiniV3D.cpp):
- The V3D page table is filled one physically contiguous run at a time. `getPhysicalSegment()` searches the
  descriptor from its start, and it was called for every 4 KiB page. In QEMU this step took 233 of 329 ms for 27
  buffers, and now takes 2-4 ms in a report of hundreds. `v3d_ptcheck=1` checks every entry against the old
  per-page lookup: 80,683 entries, none wrong.
- A new buffer is not zeroed a second time. The VM's zero fill is already there, so only the cache flush is left.
  `v3d_zerocheck=1` reads every new buffer: 514 buffers, all zeroes.
- The pool gives the smallest buffer up to a quarter larger than asked, since Mesa keeps its own size. When the pool
  is full, the oldest buffers are freed to make room, instead of the new one being refused.
- The `v3d:` report splits a new buffer's time into pages (wiring), kernel mapping, cache flush and page table; then
  the lock, the page-table fill and the V3D's TLB flush.

In QEMU, `WSGL=force` with 30 moves: 535 buffers, 265 MB, 2.0 us per KB (it was 7.5): about 1 ms each, not 12.
Most of what is left is the VM wiring the pages.

**Calls to the V3D driver by trap.** On the Pi, Mesa's SUBMIT_CL took 214 us, but the driver's own part
(`v3d: N jobs handed in, X us each in the kernel`) is 10-20 us. The rest was the Mach message of
`IOConnectCallStructMethod` and the reply. tvpi-drm now makes every call with `IOConnectTrap3(connection, 0,
selector, struct, size)`. `MiniV3DUserClient::trapCall` copies the struct in and runs the same `externalMethod`, then
copies the struct back out. Everything a client holds is under `gLock`, so the trap needs no lock of the client's.
The message path also held the client's lock through every WAIT_BO and SYNCOBJ_WAIT. Without that, one thread
waiting no longer holds up another thread's submit. At open, tvpi-drm asks selector 0: a kernel with the trap
answers "unsupported", and an older kernel answers success having done nothing, so tvpi-drm falls back to messages.
`TVPI_DRM_MESSAGES=1` forces messages. The `tvpi-drm:` stats line says `(by trap)` when the trap is in use. In
QEMU (`WSGL=force`), SUBMIT_CL went from 90-110 us to 43-84 us. GEM_CLOSE, SYNCOBJ_* and MMAP_BO now take 13-36 us.

**Buffers from the pool, back to the same task.** A buffer taken from the pool was zeroed through its write-combined
kernel mapping: 0.6-3.5 ms each in QEMU and about 0.7 ms on the Pi, no faster than a new buffer. Mesa's own buffer
cache (`v3d_bo_from_cache`) hands back used buffers of any name, so Mesa never counts on a new buffer being zeroes.
A buffer now remembers the task it was last given to (`get_task_uniqueid`), and is zeroed only when another task gets
it. `v3d_zeroreuse=1` zeroes every time, as before. The report says how many were zeroed. In QEMU, 147 buffers taken
from the pool took 786 us in all, about 5 us each.

**The frame into the display surface by the GPU.** With OpenGL ES, CoreAnimation still draws each frame into a
surface of its own and then has `IOMFBDisplay::finish_update` copy it into the display's surface (`copy_surface`, the
call at 0x18ade2d64 in QuartzCore 1195.9). libtvpi answered that copy with the CPU: lock the source, which waited for
the GPU to finish the frame, then copy 8 MB. In QEMU that was 30% of the window server's GL thread (glprof), with lock
waits of 7-100 ms a frame. Now:

- libtvpi asks libtvpi-gl first (`tvpi_gl_copy_surface`). If the source is a surface eagl draws into, the GPU blits
  eagl's texture of the frame straight into a texture that is the display surface's memory, and nothing waits.
  `glcpucopy=1` brings back the CPU copy. libtvpi's `copy_iosurface:` line every 10 s counts copies and how many
  went by the GPU.
- A V3D job that names a surface the display is showing waited in `submit()`, in the window server's thread, up to
  20 ms. With the GPU copy, that put a wait for the display's flip into every frame. The job thread now does that
  wait before it starts the job (`shownWait`), and the window server goes on. `v3d_shownsubmit=1` brings back the
  old place.

In QEMU (`WSGL=force`, 60 moves, `glprof=1`), a copy takes 0.6-0.8 ms of the window server's time instead of 5-28
ms. The GL thread is idle in `mach_msg` 53% of the time, where it was never idle before. QEMU's V3D draws nothing,
so only the Pi can show the frame is right.

**Not held for the display any more.** On the Pi (13 Dec), scrolling the Home screen ran at 4-11 frames a second with
the V3D a fifth busy and the GL thread 79% idle: swaps waited 95 ms (172 at most) for their GPU work, and 106 jobs in
19 s "waited for the display". Logged one by one in QEMU, every one of them was a display copy into the display
surface still on the screen: CoreAnimation reuses it before the flip to the other one has been taken. `shownWait`
held such a job until the surface left the screen, and as the V3D does its jobs in order, every job behind it (the
next frames' drawing) waited too. The CPU's copy before never waited for this. Now `shownWait` only counts them
(`v3d: surfaces: ... N jobs named one on the screen`); `v3d_shownwait=1` waits as before. At worst, part of a frame
shows one refresh early. QEMU, same run (`WSGL=force`, 60 moves, network on): 10-15 frames a second became 18-28;
swaps waited 52-82 ms for the GPU, not 250 ms (the timeout).

(Tried first and dropped: raising `shownReading` after the swap's GPU wait instead of before it. It changed nothing:
the copy that waited wasn't the swap's own.)

**Mesa's shader cache, a file for each shader.** Next on the Pi, after that: 22.6% of the GL thread's time in
`close()`, from Mesa's shader cache database (the default): at every lookup it opens its two files for writing, locks
them and closes them, and on the USB root the close is slow (`glLinkProgram` up to 221 ms; 12% more waiting for the
database's lock). eagl now sets `MESA_DISK_CACHE_MULTI_FILE=1` before Mesa starts: a lookup opens one file to read.
QEMU never showed it (its disk is fast): there the database's frames went from 43 profile lines to none, and the
Home screen came up as before. `glenv=MESA_DISK_CACHE_MULTI_FILE=0` for the database again.

**One copy a frame, of what changed.** On the Pi (22 Dec), in the busiest 10 s, full-screen lists took 2.0 of the V3D's
3.7 s of rendering: 552 of them for 236 frames shown, most of them two copies a frame. The first was eagl's "mirror",
the frame into CoreAnimation's own surface; the second goes from there to the display.
- The mirror is left out for a picture that goes to the display by the GPU. Its own surface is filled only when
  something reads it (`surface_settle()`), or after 8 flushes in a row with nothing shown. CoreAnimation flushes up to
  4 times for a frame, so a limit of one flush saved nothing. `glmirror=1`: always, as before.
- Each display surface keeps up to four boxes of what it lacks (`damage()`, `userland/eagl/boxes.h`, tested by
  `scripts/test-boxes.sh`), and only those are copied, in whole tiles. In practice it
  is one box: CoreAnimation redraws one rectangle around all that changed, on the Home screen often most of it. `gldamage=0`: all
  of it. A GL call that draws and is not followed (`untracked` in `mkeagl.py`) makes everything count as changed.
- `gldamage=check` reads both pictures back after every copy and compares them (use it with `WSGL=software`: QEMU's
  V3D draws nothing). `gldamage=checkbad` forgets the draws, and the check must then report wrong pixels.
- QEMU, 22 Dec: frames copied into CoreAnimation's own surface went from about 250 in 600 frames to none after the first
  600; the display copy is 55-70% of the pixels on the Home screen and 28% in Settings. 62 of 62 copies right to the
  pixel in Settings (`WSGL_KEYS`), 48 of them partial; `checkbad` found 5 of 7 wrong. On the Pi (23 Dec) the picture is right and scrolling
  was still uneven, 18-58 frames a second: the L2 cache, below, was the larger cost.

**Smaller things from the same run.** Mesa hashed a SHA-1 for each shader lookup of a draw (now a plain hash), and
opened `/dev/null` for each fence (now a duplicate descriptor). The self-test `tvpi-gltest` took 1.9 s of GPU time while
the Home screen was in use: it runs only with `gltest=1`. `arm_boost=1` is in the Pi's `config.txt`; the kernel sets the
ARM clock to whatever maximum the firmware gives.

**Writes wait in memory** (`bsd/dev/arm/bcm_usb_queue.h`). The stick needs about 45 ms for a small write, and tvOS makes
thousands: reads waited behind them, and Settings took 20 s to open. Writes now go into a 256 MB queue, in order,
flushes included, and are written when the screen has been still for 5 s and nothing was read for 2 s, when they are
3 minutes old, or when the queue is 3/4 full. A power cut loses the newest writes; what is on the stick is always an
earlier consistent state (fsck clean after a cut with 4,838 writes queued). The log says `everything is on the stick`
when it is safe to pull the power. `usbqueue=0`: no queue. With a stick as slow in QEMU (`usbslow_us=45000`), the Home
screen came after 394 s instead of 556.

**The queue kept everybody else from the stick** (25 December, seen on the Pi). A minute after the start the Home screen
stood still for 34 s: `glLinkProgram`, which reads Mesa's shader cache, took all of it, while 50 MB went to the stick, up to
0.95 s a write. The queue's thread gave up the stick's lock (`sd_lock`) after each write and took it again at once, and
XNU's mutex is not fair, so a read never got it. The screen stood still, so the queue went on. The keyboard needs the
same lock, so no key got through either.
- Reads and the keyboard now say that they wait (`ux_wanted`), and the queue lets them go first. If it is 3/4 full it gives
  them at most 100 ms between two writes.
- A key counts like a new frame: nothing is written for the next 5 s.
- A key that comes while the stick is busy with a write is handed to tvOS from inside that wait (`uk_deliver()`).
- The log says `waited for their turn: a read N ms, a key N ms at most` when one waited more than 20 ms.
- QEMU, 300 ms a write (`usbslow_us=300000`): as it was (`usbfair=0`) no Home screen in 13 minutes, the stick only written to;
  now tvOS starts, and a read waits 368 ms at most, about one write. At 45 ms a write: 67 ms, and keys under 20.

**The kernel emptied the shared L2 cache at every wait** (23 Dec). On the Pi a draw call took 207 microseconds and
`glUseProgram` 12, far more than their instructions explain. For processors that are not Apple's, XNU's
`platform_cache_idle_enter()` (`osfmk/arm/caches.c`) flushes the data cache "to the point of unification" before each
WFI. Its loop (`DCACHE_SET_WAY`, `osfmk/arm64/caches_asm.s`) counts levels from 0 up to and including the number it is
given, and it is given a count (LoUIS = 1): so it cleans and invalidates L1 and also the 1 MB L2 that all four cores
share, about 17,000 lines, whenever any core has nothing to do. An A72 keeps its caches coherent through WFI, so the
kernel now does nothing there on the Pi 4 and 5 (`idleflush=1`: as before).

- `tools/glcost` (`run.sh IMAGE OUTDIR`, `report.py OUTDIR`) is a QEMU plugin with a model of the A72's caches and TLBs;
  it charges each GL call its instructions and misses, cache maintenance included. Its times are estimates, good only
  for comparing. A draw's L2 misses went from 556 to 179 and its estimated time from 108 to 58 microseconds.
- Then `glBindTexture` was the dearest (about 96 microseconds): eagl added up all of each IOSurface each frame to see
  whether it had changed. It now adds up one cache line in 13, and all of it when those changed or every 8th frame at
  the latest: about 16 microseconds.
- The flush also hid any cache maintenance a driver had forgotten. `tools/cachecheck` with
  `dma=on,swclean=off,genet=0xfd580000` checks for that: every read and write of RAM by a device, the V3D's pages at each
  job, uncached accesses and instruction fetches, against what the processors' caches may still hold. With
  `noclean=on` (no cleaning counts: the control) it must report everywhere, and does.
  Without the flush, from boot through 10 moves on the Home screen with Ethernet: 3.8 million device transfers, 348 GPU
  jobs (11.8 million pages looked at) and every instruction fetch, nothing stale; the one place reported is the poll of
  the USB event ring, which reads an event again after it has seen it.
- `pmu=1` prints what the processor's counters say on the Pi every 10 s: instructions per cycle, L1 and L2 refills,
  and the time of a load from 16 KB, 128 KB, 512 KB and 4 MB.
- **On the Pi, without the flush** (23-24 Dec): a draw call takes 92 microseconds on average over the run, not 194, and about 50
  while the Home screen scrolls. The Home screen scrolls at about 53 frames a second and Settings at 23-36; over the whole run
  46, against 43 before. No V3D job failed.
- What is left: about five frames a second take 40-65 ms. The V3D makes about 11 passes for a frame, and loading and
  storing tiles between them is half of its time. A new texture takes about 6 ms, most of them while Settings opens (2.3 s). The first two seconds
  of scrolling run at 19-25 frames a second.

**Fewer passes** (`userland/eagl/later.h`, 28 December, in QEMU). The V3D draws tile by tile into its own memory; each time
CoreAnimation goes from one texture to another, the tiles are stored, and loaded again later. That costs about 1 ms a
megapixel, and an ordinary picture of the Home screen loaded 8.5 and stored 8.5, in 56 passes. The draws are now written down
until the picture is complete, and then made in an order that needs few passes; what nobody would see is left out, small
textures share one, corners are rounded in the picture's own fourth channel, and what is only blurred is drawn at half or a
quarter of its size. The head of `later.h` lists it all.

| Megapixels of tiles | loaded | stored | to the display | on the Pi, reckoned |
|---|---|---|---|---|
| an ordinary picture, before | 8.5 | 8.5 | 2.1 loaded, 2.1 stored | 21 ms |
| an ordinary picture, now | 0.4 | 3.4 | 2.1 stored | 6 ms |
| the first one after a key (two wallpapers blurred), now | 0.9 | 13.3 | 2.1 stored | 16 ms |
| some pictures while an app opens | 10 | 27 | 2.1 stored | 39 ms |

- The picture is drawn in one pass, so Mesa stores each tile twice, in the texture and in the display's surface
  (`v3d_tlb_blit_fast`), and nothing is loaded for the copy: 141 copies of 209 in a test.
- `gllater=check` with `WSGL=software` draws every picture both ways and compares the textures: the screen differs by at
  most 3 of 255 on the Home screen and 5 while an app opens. The pill at the top right differs by up to 113, also with the
  order left as it was (`gllater_same=1`): it is the check or the software driver.
- `gllater=0` turns it off. The V3D itself has not drawn this yet: that and the times are for the Pi to say.
- Mesa asked the kernel for some 75 new buffers a second, up to 47 ms in one picture on the Pi. Sizes now go in steps
  of an eighth, and free buffers are kept for 15 s, 128 MB at most.

**The processors in the first minute.** `tvpi_top=1` names twelve processes, and the first line counts from the start of the
machine. On the Pi all four processors are busy for the first minute, and the Home screen's thread has to wait its turn.
- 25 more daemons are left out (`LEAN` in `tools/trim-jobs.py`): start-up takes about half the processor time (35 s to 18 on
  the Mac's cores). Home, Settings, video, sound and the YouTube app work without them.
- Two of the kernel's threads looked at a register all the time, for the end of a write to the stick and for room in the
  serial port's FIFO: 22% of a processor. They sleep now. `uart_slow=1` gives QEMU's serial port the speed of a real one.

**Open: one "Non-monotonic time" panic in QEMU.** Once, in one QEMU run: `check_monotonic_time` in `thread_invoke`
on CPU 0, last_dispatch 1.9 ms after the time just read, in a thread blocked in USB-root disk I/O
(`ux_wait_event`). The loader zeroes CNTVOFF_EL2 on every core and nothing in the kernel writes the timebase. A second
one in QEMU on 13 Dec: `recount.c:585 lhs->rsn_time_mach >= rhs->rsn_time_mach` in `recount_enter_user` (logd_helper),
again two readings of the counter on the same CPU, the second 0.7 ms before the first. Both only in QEMU (TCG), never
on the Pi.

### Testing without a Pi

QEMU has no V3D. `patches/qemu-pi4-v3d.patch` adds a small model: the bridge, `PM_GRAFX`, the ident registers, the
MMU's page-table walk, TFU copies of 32-bit pixels, and the interrupt. A register read while the V3D is off returns
`deadbeef` and is logged. Control lists aren't run: a list ends 300 microseconds after it is started
(`RPX_V3D_JOB_US`) and nothing is drawn. The model forgets its registers when it is powered off, so a driver that
doesn't set them up again after a reset fails.

| Test | What it shows | Result |
|---|---|---|
| `scripts/test-v3d.sh` | power, ident, MMU, two TFU jobs through the queue | PASS |
| `V3D_BREAK=1` (bridges not started) | a failure is reported as one | FAIL, as it must |
| `V3D_BREAK=2` (TFU destination read-only) | the MMU's complaint, the reset after it | FAIL, as it must |
| `RPX_V3D_JOB_US=20500 V3D_ARGS=v3d_poll_ms=300` | the interrupt alone ends a job: 24 ms, and 303 ms with `v3d_irq=0` | PASS |
| `GL_SOFTWARE=1 scripts/test-gl.sh` | Mesa and the test inside tvOS, drawn in software | 15 of 15 pixels |
| `scripts/test-gl.sh` | Mesa's `v3d` on the kernel driver: 97 list jobs, 3 TFU jobs, no buffer left behind | runs to its end |
| `RPX_V3D_OOM_EVERY=3 scripts/test-gl.sh` | the binner given more memory 32 times | no job failed |
| `RPX_V3D_HANG_AT=20 scripts/test-gl.sh` | a render job that never ends | one reset, the other jobs ran |
| `scripts/test-wsgl.sh` | the window server on OpenGL ES, Mesa's software driver: the Home screen, a key | the pictures of the software renderer, but for the backdrops |
| `WSGL=force scripts/test-wsgl.sh` | the window server on Mesa's `v3d` and the model: the display's IOSurfaces as the V3D's buffers, over 100 frames of jobs | backboardd started once, no job failed, no reset; the screen stays as it was (the model draws nothing) |
| `WSGL=1 scripts/test-wsgl.sh` | the test pictures on the model, which draws nothing | both come out wrong, and the software renderer stays, as it must |
| `scripts/test-usb-keyboard.sh` | 1920x1080 in two pages, CoreAnimation's software renderer: the Home screen, keys | PASS; the firmware model is told each page in 20-320 microseconds |
| `WSGL=software WSGL_SWITCH=1 scripts/test-wsgl.sh` | the same display under OpenGL ES, then the key `G` | the Home screen under OpenGL ES, flipping; the first run's check for the Home screen coming back was wrong (fixed) |
| `scripts/test-usb-keyboard.sh`, HVS model | the window server's frames shown by the HVS as they are (scanout), software renderer | PASS; every frame while moving scanned out, the pictures right |
| `RPX_HVS_REWRITE_S=150 scripts/test-usb-keyboard.sh` | the firmware writes its list elsewhere during the boot | `THE DISPLAY LIST CHANGED` at the next flip, then the firmware's pages and copies; PASS, the pictures right |
| `WSGL=software WSGL_SWITCH=1 scripts/test-wsgl.sh`, HVS model | scanout of frames drawn by OpenGL ES (software), then `G` | PASS; Home again after `G` |
| `WSGL=force scripts/test-wsgl.sh`, HVS model | scanout of the V3D's buffers | PASS; every frame a V3D buffer shown as it is, no job failed |
| `WSGL=force scripts/test-wsgl.sh`, buffer pool | buffers taken from the pool | PASS; in the busiest 10 s Mesa's `CREATE_BO` took 79 ms in all instead of 653, then 10 ms; a buffer from the pool about 80 us, a new one 2.8 ms |
| `SNAPSHOT=off scripts/test-gl.sh`, twice on one image | Mesa's shader cache from boot to boot | the first boot writes 101 files (1.3 MB); the second finds every shader, its first frame 186 ms instead of 262 |

| `scripts/test-video.sh`; with `GL=software`; with `BOOTARGS=fb_film=0`; with `RPX_HVS_REWRITE_S=66` | five films: H.264 720p and 1080p, HEVC 1080p of 8 and 10 bits, HEVC 4K of 10 bits | PASS: every frame's CRC right, none dropped; the screen 35-37 dB from ffmpeg's frame, 4K 27 dB (halved) |

QEMU's framebuffer is at most 2560 lines high, so the loader gets two pages of 1080 lines there and not the three
it asks for first. With one page (a firmware that gives no more) the display draws into the page that is shown, as
before; that was run too. QEMU has no HVS either: `patches/qemu-pi4-hvs.patch` puts a device there that reads as
zeroes, so that the kernel's report of the display lists can run.

On the Pi 4B (12 December 2026, `TVPI_GL=1`): the V3D's start-up check passed; `gltest` 21 of 21 pixels drawn
by the V3D, among them 6 in an IOSurface's memory; both of the window server's test pictures right, and the window
server on `CA::OGL::GLESContext` drawn by V3D 4.2.14.0. The loader got three pages of 1080 lines, the firmware
showed each page it was told of (150-200 microseconds a flip), and in the firmware's HVS display list the
framebuffer's address is word 5 of the plane. In the first minute no V3D job failed and there was no reset. Frames
of the Home screen take 2-18 ms when little changes, 40-80 ms for a whole new screen; the processor's copy of
each frame into a page is 5-6.5 ms of it.

The model is this project's reading of Linux and Mesa, and it draws nothing. A pass in QEMU says the driver and
Mesa do what they mean to. Whether the V3D draws what Mesa asks for, and how fast, only the Pi says: there the
`gltest:` lines carry the pixels and the frame times.

## 26. Ethernet: GENET on the Pi 4

The Pi 4B's wired Ethernet is a Broadcom GENET v5 MAC inside the BCM2711, at 0xFD580000 (device tree
`ethernet@7d580000`, `brcm,bcm2711-genet-v5`), and a Broadcom BCM54213PE PHY on the MAC's MDIO bus at address 1,
connected over RGMII (`phy-mode = "rgmii-rxid"`). `bsd/dev/arm/bcm_genet.c` drives both and attaches `en0`;
its DHCP client (`bsd/dev/arm/tvpi_dhcp.h`) gives `en0` its address. It is on by default. No boot-arg is needed on
the Pi (hardware builds already have `vnet=0`); `genet=0` turns it off.

**The driver** follows U-Boot's `drivers/net/bcmgenet.c`, a small polled driver for the same MAC, and Linux's
`bcmgenet.c`, `bcmmii.c` and `drivers/net/phy/broadcom.c`, and uses their register names.
- Reset: RBUF flush, UMAC soft reset with the RGMII loopback on (it keeps the RX clock stable), MIB counters,
  1536-byte frames, RBUF's 2-byte alignment (the IP header lands 4-byte aligned), all interrupts masked.
- One receive ring and one transmit ring: ring 16, the default queue. Each uses the first 128 of GENET's 256
  descriptors. GENET keeps its descriptors in registers. The buffers are static, 2 KiB each, and aligned so no
  cache line is shared with anything else.
- GENET's DMA does not snoop the A72's caches. A transmit buffer is cleaned to the point of coherency before its
  descriptor is written. A receive buffer is cleaned and invalidated before it goes back to GENET, and again
  before it is read.
- The station address comes from the firmware first: mailbox tag `GET_BOARD_MAC_ADDRESS`, the same OTP value
  the firmware writes into the device tree as `local-mac-address`. If that fails, it uses what the firmware left
  in UMAC_MAC0/1, and failing that a random locally administered address. The address filter (MDF) holds
  broadcast, our address and the multicast groups joined; past 17 entries it goes promiscuous, as Linux does.
- The PHY: soft reset, then the RGMII clock delays as Linux sets them for `rgmii-rxid`. The PHY delays RXC
  (AUXCTL MISC shadow, RGMII skew on) and turns its own TX clock delay off (shadow 0x03, GTXCLK). The MAC's
  "ID mode" delays TXC. Then autonegotiation at 10/100/1000 with pause. GENET has no 1000 half duplex.
- A kernel thread polls, as `tvpi_vnet` does: both rings every millisecond, and the PHY's link every 500 ms.
  On link up it sets the UMAC's speed and duplex and enables TX and RX; that is the `genet: link up, ...` line.
  `ifconfig en0` shows the media (`SIOCGIFMEDIA`), and link changes are posted as `KEV_DL_LINK_ON/OFF`.

**DHCP inside the kernel.** The console root has no DHCP client, and under tvOS configd's starts much later, so the
driver's thread runs one from link up. Under tvOS, it hands over to IPConfiguration (see "What Settings reads" below).
- It builds DISCOVER and REQUEST frames itself and sends them with the driver's raw transmit. It takes the
  replies (UDP to port 68) off the receive path.
- With an ACK it sets the address with `SIOCAIFADDR` and the default route with `RTM_ADD`, the way ifconfig and
  route do.
- It renews at T1 and drops the address when the lease ends. On link up it starts again, asking for the address
  it had.
- The lease is in sysctl `net.tvpi_lease` (`en0 <address> <mask> <router> <dns>`). libtvpi's configd part now
  takes the router and DNS server from there, and falls back to QEMU's .2 and .3 when the lease is not there.

**QEMU.** `patches/qemu-pi4-genet.patch` (applied by `scripts/build-qemu.sh`) adds `hw/net/bcm2711_genet.c`: GENET
v5 and a BCM54213PE. `RPX_GENET=1` puts it at 0xFD580000, on SPIs 157 and 158, in place of the virtio-net slot.
It takes the first `-nic`, e.g. `-nic user`. The model has:
- the registers above, MDIO and the PHY's MII, AUXCTL and shadow registers;
- autonegotiation that ends at once at 1000 Mb/s full duplex, with the link following QEMU's link state;
- ring 16's descriptors, indices and descriptor pointers, with DMA to and from guest memory;
- the RBUF options, CRC forwarding and the MDF filter, and INTRL2.

The firmware mailbox's board MAC address is made the NIC's, as on a Pi. The model does not have rings 0-15,
checksum offload, the hardware filter block or flow control.

**Tests.**

| Test | What it does | Result |
|---|---|---|
| `scripts/test-ethernet.sh` | console root, `vnet=0`, `RPX_GENET=1 -nic user`. The kernel's self-test (`nettest=1`) pings the router once it has a lease, then fetches a page with a random token and 2 MiB of random bytes from an HTTP server the script runs on the host | PASS in about 11 s: PHY `600d:84a2`, link up at 1000, lease 10.0.2.15/24 with router 10.0.2.2 and DNS 10.0.2.3, ping 3/3, the token, 2 MiB with the right FNV-1a; 1,473 frames in, 756 out, both rings round many times, no errors |
| `tools/cachecheck/run.sh` with `genet=0xfd580000` | the cache checker, now also following GENET's descriptor and index registers: `DMA_TX_DIRTY`, `DMA_RX_DIRTY`, `DMA_RX_STALE` (see the plugin's header) | normal build: no reports of any kind over a lease, a ping and 512 KiB in (375 frames in, 217 out). `genet_nosync=1`: 226 `DMA_TX_DIRTY` and 44,597 `DMA_RX_STALE`, so the checker sees a missing clean or invalidate. `DMA_RX_DIRTY` stays 0 there because the CPU never writes a receive buffer |
| tvOS in QEMU over GENET | the USB tvOS image (a clone, `snapshot=on`), `vnet=0`, `RPX_GENET=1` | Home in 248 s. The kernel's lease and a 3/3 ping, then the system's own traffic: 57,820 packets in the capture, DNS for time.apple.com, gateway.icloud.com, OCSP, updates and the CDN answered by 10.0.2.3, and 264 TCP connections opened (SYN and SYN-ACK), most to Apple's 17.253.x. The image still has the old libtvpi, so configd gets QEMU's .2/.3, not the lease |
| the virtio slot, no `RPX_GENET` | the old path | `tvpi_vnet` attaches en0 as before; `bcm_genet` says nothing |

`tvpi_vnet` sent its frames from 00:00:00:00:00:00. The link-layer address it set after `ifnet_attach` never
reached the framer, and QEMU's virtio-net, left promiscuous, hid it. Both drivers now pass the address to
`ifnet_attach`. GENET's filter showed the bug: slirp's ARP replies went to 00:00:00:00:00:00 and were dropped.

**Boot-args.**

| Boot-arg | Effect |
|---|---|
| `genet=0` | off |
| `genet_mac=xx:..:xx` | the station address |
| `genet_phy=N` | the PHY's MDIO address (default 1; 32 scans) |
| `genet_rgmii=0` | the default: Linux's `rgmii-rxid` |
| `genet_rgmii=1` | the PHY delays both clocks, MAC ID mode off |
| `genet_rgmii=2` | U-Boot's way: MAC ID mode off, the PHY's delays left as the firmware left them |
| `genet_speed=100` | advertise at most 100 Mb/s (also takes 10) |
| `genet_dhcp=0` | leave en0 unconfigured |
| `genet_trace=N` | log the first N frames each way |
| `genet_poll_us=N` | how often the rings are looked at |
| `nettest=1`, `nettest_http=a.b.c.d:port/path[,...]` | the self-test |
| `genet_nosync=1` | skip the DMA cache maintenance, only to show that the checker finds it |

**On the Pi 4B** it works with the defaults: `genet: link up, 1000 Mb/s full duplex`, the board's own MAC address from the firmware,
a DHCP lease within about 3 s, and the handover to IPConfiguration (below) in each of the last four boots. No boot-arg had to be changed.

QEMU proves the register sequence, the rings and the DHCP client. This is what it could not prove before that, and where to look if a
board behaves differently:
- **The RGMII delays.** If the delays are wrong, the link comes up but no frame gets through: no DHCP offer,
  `rx 0` or receive errors with `genet_trace`. Linux and U-Boot do this differently. Linux runs with MAC ID mode
  on and the PHY's TX delay off; U-Boot runs with ID mode off. The default is Linux's way; `genet_rgmii=1` and
  `=2` are the other two.
- **The PHY's timing.** Autonegotiation takes 2-3 s on a real link. The link poll waits for it, and DHCP starts
  only at link up. A slow DHCP server is retried at 1, 2, 4, 8 and then every 16 s.
- **The MAC address.** It should be the board's own (`dc:a6:32:...`, `e4:5f:01:...`, `d8:3a:dd:...`) with
  `(firmware)` after it. `(random)` means the mailbox call failed.
- **The caches.** QEMU has none. The checker covers the order of the cleans and invalidates; it cannot cover a
  PoC that is not where the driver thinks it is.
- **The rest.** GENET's clocks and power are left as the firmware set them, as U-Boot leaves them. A full
  1 Gb/s stream on a 1 ms poll can outrun 128 receive buffers.

### What Settings reads

Settings' Network page is `TVSettingsNetworkViewController`. Its data comes from TVServices.framework's
`TVSEthernetInterface` (disassembled from the 23L243 shared cache):
- `+RJ45EthernetInterface` goes through `+[TVSNetworkUtilities _networkServices]`. That is `SCPreferencesCreate`,
  `SCNetworkSetCopyCurrent` and `SCNetworkSetCopyServices`, keeping the services that have an IPv4 protocol. These
  are the persistent preferences (`/private/var/preferences/SystemConfiguration/preferences.plist`), not the
  dynamic store. It takes the first enabled service whose interface is `en0` (`_supportsInterface:`: "Interface name
  is not en0 so is not built-in ethernet") and of type Ethernet.
- Configure IP (`shouldUseDHCP`) is the service's IPv4 `ConfigMethod` in the preferences.
- Connected (`active`) is `State:/Network/Interface/en0/Link` `Active`.
- IP Address, Subnet Mask and Router are `State:/Network/Service/<id>/IPv4`, merged over `Setup:`.
- DNS is the preferences' DNS `ServerAddresses`, or else `State:/Network/Service/<id>/DNS`.
- Ethernet Address is `SCNetworkInterfaceGetHardwareAddressString`, which is the controller's `IOMACAddress` in
  IOKit.
- The "physical network available" state behind the system's network status (`_updatePhysicalNetworkState`) is the
  same: a service from the preferences, its interface's Link, and an IPv4 address in its state.

So the old libtvpi keys in the dynamic store (section 19) could not help: there was no service in the preferences
and no MAC address. Both come from SystemConfiguration's interface list, and that list is built from IOKit.

**What was added:**
- **en0 in IOKit.** `iokit/Kernel/MiniIONetworkStack.cpp` has `MiniIONetworkInterfacePublish`. It creates an
  `IOEthernetController` under IOResources, with `IOMACAddress`, `IOVendor` and `IOModel`. Under the controller is
  an `IOEthernetInterface`, a subclass of `IONetworkInterface`, with the properties IONetworkingFamily would set:
  `BSD Name` en0, `IOInterfaceType` 6, `IOInterfaceUnit` 0, `IOInterfaceNamePrefix` en, `IOBuiltin`,
  `IOPrimaryInterface`, the MTU and the header lengths. `bcm_genet.c` calls it after `ifnet_attach`. The entries
  only describe the interface: they have no user client and carry no traffic. Because the interface already has a
  unit, configd's interface namer has nothing to name. It records en0 in `NetworkInterfaces.plist`, and on the first
  boot PreferencesMonitor writes an "Automatic" set with an Ethernet service for en0, using DHCP.
- **Who runs DHCP: IPConfiguration, after a handover.** Once the service exists, IPConfiguration runs DHCP on en0.
  The kernel's client (`tvpi_dhcp.h`) still starts first, at link up, because the console root and the early boot
  have no other client. `genet_output` passes every frame from the stack to `dhcp_output`. The first DHCP request
  from user space (UDP 68 to 67) hands en0 over: from then on the kernel's client sends nothing, lets replies through
  to the stack, and doesn't restart on link up (`genet: DHCP: a client in user space (IPConfiguration) asks for a
  lease ...`). The kernel's address stays on en0 until IPConfiguration's address is there, so there is no gap. If
  IPConfiguration gets a different address, the kernel's is removed. The default route belongs to IPMonitor. The
  kernel and IPConfiguration never both answer: the kernel stops sending at the handover. `genet_dhcp=0` still turns
  the kernel's client off.
- **libtvpi** in configd checks IOKit for an `IONetworkInterface` with `BSD Name` en0. If it is there, libtvpi writes
  none of its `Setup:`/`State:` keys, which would only fight PreferencesMonitor over `Setup:`. Its keys stay for an
  older kernel and for `tvpi_vnet`.

**Test: `scripts/test-settings-network.sh`.** It boots the USB tvOS image (`snapshot=on`) with `vnet=0`,
`RPX_GENET=1` and `-nic user`, then goes Home, Down, Right ×6, Return to open Settings, and Down ×9, Return to open
Network. It checks the serial log and the packet capture and takes screenshots. The image needs the new libtvpi
(`install-gl.sh`).

| Check | Result |
|---|---|
| registry | `MiniIONetworkStack: en0 in the registry, under an IOEthernetController with 52:54:00:12:34:56` |
| handover | kernel lease 10.0.2.15 at boot, then `genet: DHCP: a client in user space (IPConfiguration) asks for a lease on en0; the kernel's stops, leaving 10.0.2.15` |
| capture | the kernel's DISCOVER/OFFER/REQUEST/ACK, then IPConfiguration's own (another xid) ending in an ACK; after it, 168 DNS answers and 290 TCP SYNs out with 290 SYN-ACKs back (95,629 frames) |
| screen | Network: Ethernet **Connected**; IP Address 10.0.2.15, Subnet Mask 255.255.255.0, Router 10.0.2.2, DNS 10.0.2.3 (and fec0::3 from slirp's IPv6), Ethernet Address 52:54:00:12:34:56 (`docs/tvos-settings-network.png`) |
| `scripts/test-ethernet.sh` (console root) | still PASS: no user space, no handover, the kernel's client as before |

![Settings > Network over GENET in QEMU](tvos-settings-network.png)

On the Pi, the handover works as in QEMU (`a client in user space (IPConfiguration) asks for a lease on en0; the kernel's stops`),
and the system's traffic goes through it. The Network page itself has only been looked at in QEMU. The first boot also writes `preferences.plist` and `NetworkInterfaces.plist`
under `/private/var/preferences/SystemConfiguration` on the stick. IPConfiguration's DHCP goes through the same
`genet_output` and receive path that already carries the system's traffic.

Left over: interrupts (SPIs 157/158) instead of the poll, checksum offload, an ARP check that the leased address
is not taken, and an IOKit entry for `tvpi_vnet` (QEMU's virtio-net), which still uses libtvpi's keys.

## 27. Sound over HDMI

Sound goes from an app to `audiomxd`, tvOS's audio server, through a plug-in of ours into the kernel, and by DMA into the
HDMI block of the Pi 4. It has been proved in QEMU; on a Pi it is untested as of 24 December 2026.

### The kernel: `/dev/tvpi-audio`

`bsd/dev/arm/bcm_hdmi_audio.c`. The firmware sets the picture up; the driver adds the sound to its signal: the FIFO that
takes the samples (the MAI), the audio InfoFrame, and N and CTS, from which the TV makes 48 kHz again (6144 and 148500 at
1080p60). The registers are after Linux's `vc4_hdmi.c`.

- **A ring that plays for ever.** One DMA channel, paced by the FIFO (DREQ 10), plays 256 pieces of 192 frames, 1.024 s in
  all. After each piece a second control block copies silence over it. So there are no interrupts, nothing runs on the
  processors while there is sound, and when nobody writes, silence follows by itself.
- **Frames have numbers.** `pwrite()` at 4 × the number puts frames in their place; `read()` gives the number that plays now
  and when that was. Frames too late, or more than a ring ahead, are left out and counted (`sysctl kern.tvpi_audio`).
- The FIFO wants IEC 60958 subframes, with preamble, channel status and parity, which the driver makes.
- The sound starts at the first read or write. Boot-arg `hdmiaudio=0`: no device. If the firmware chose DVI, there is no
  sound and the log says so; `hdmi_drive=2` in `config.txt` (our scripts write it) makes it HDMI.

### The audio server: `TvpiAudio.driver`

`userland/audio`, an `AudioServerPlugIn` in `/System/Library/Audio/Plug-Ins/HAL`. tvOS's virtual audio device looks for a
device with the UID `HDMI` and builds its route on it: apps see "Apple TV (HDMIOutput)", 48 kHz, 2 channels.

### 24 MHz

With all of that in place no tone played. The audio server asked for a first cycle and gave up after 3 s (-66681). A trace of
the plug-in's clock showed why: the server's own sample times ran ahead of the clock by exactly 54/24. **CoreAudio has the
rate of the processors' counter compiled into it, 24 MHz**, in some 25 places (`AudioGetHostClockFrequency`, `HALS_IOClock`,
`configure_thread_for_realtime`, ...): on every Apple device it is that. It doesn't ask `mach_timebase_info`. The Pi 4's
counter runs at 54 MHz.

The BCM2711 has a prescaler between the crystal and the counter (`0xff800008`: rate = crystal × register / 2^31), which the
firmware leaves at 1:1. The loader (`loader/Timebase.c`) sets it to 954437177, 24.000000 MHz, before anything else, then
measures the counter against the system timer, which has its own divider. If the rate isn't 24 MHz it puts the old value
back, and the log has `The counter stays at ... no sound`. The kernel takes the rate from the device tree and gives it to
programs, so everything that asks stays right. `CNTFRQ_EL0` still says 54 MHz, because only EL3 can write it; nothing here reads it
after the loader.

### Testing without a Pi

`scripts/build-qemu.sh` adds two models: `patches/qemu-pi4-audio.patch` (the HDMI registers, and a FIFO that takes the DMA's
words at 48 kHz and writes them to `RPX_HDMI_AUDIO=FILE`) and `patches/qemu-pi4-timebase.patch` (the prescaler).
`scripts/test-sound.sh` boots tvOS, plays the Debug app's 440 Hz tone and has `tools/hdmi-audio/check.py` read the file:

| Check | Result |
|---|---|
| subframes: preambles, parity, channel status | 12,108,288 frames, none wrong |
| the clock | 2,501,402 frames in 52,037 ms: 48.07 a ms. After only 2 s it was between 37 and 59: QEMU's DMA waits when the Mac is busy, and the driver counts a wait of over half a ring as a round. On a Pi the line `hdmi-audio: ... frames in ... ms` must say 48 |
| the tone | 2.01 s of 440.0 Hz without a click, the same on both sides |
| tvOS's own clicks when the focus moves | there: 0.32 s each |
| FilesTV: a film with AAC, a seek in it, an M4A, an MP3 at 44.1 kHz | all play in time, 440 Hz without a click for up to 29 s |
| the same at 54 MHz | FAIL: no tone, or 130 clicks in it |
| `scripts/test-sound-dma.sh`: does the DMA read what is in RAM, or something only a cache has? | nothing reported in 2,352,998 reads. With the driver's uncached mapping counted as a cached one (`wccached=1`, a control): `DEV_READ` in the ring |

The first run of the cache checker, a whole boot of tvOS with the tone, was also clean, but proved nothing: the DMA
controller's model read memory in a way the checker didn't see. It does now (`rpx_load()` in the audio patch), and the
control shows it. The new test needs only a small console root and takes a minute and a half.

Volume keys do nothing, as on an Apple TV whose TV has the volume: tvOS's own level takes 3 dB off and stays there.

What the model can't show: whether a real TV takes the packets, and what the DMA's memory type does on the real bus.

## 28. HEVC on the Pi 4's decoder

The Pi 4 has a decoder for HEVC (Linux calls it `hevc_d`, earlier `rpivid`). tvOS now uses it for every film in HEVC of 8 or 10
bits. It has been proved in QEMU with a model of the hardware; on a Pi it is untested as of 24 December 2026.

### What the hardware does, and what it leaves to software

It decodes slices: their arithmetic code (phase 1), then blocks, prediction and filters (phase 2). An interrupt ends each
phase. Everything before a slice's data is software's: parameter sets, slice headers, which pictures are references.
Software gives phase 1 a list of register writes in memory, and phase 2 some thirty registers.

`userland/hevc/hevc.c` does that part. What the registers mean is known from Linux's driver; the code is our own.

### The kernel: `MiniHEVC`

`iokit/Kernel/MiniHEVC.cpp`, an IOKit service that programs open.

- **The kernel owns all memory the decoder touches.** The program writes the packet and the list into memory it was given,
  and may only read the pictures.
- **Every command is checked and copied** (`BCM2711HEVC.h`): only registers that describe the stream, and addresses only
  inside the packet. So a program cannot make the decoder read or write anything else.
- Phase 1 may run out of memory for its results. It says so, gets more, and begins again.
- The hardware is not touched until the first film. Each step of bringing it up is logged before it is done.
- If a phase ends and no interrupt comes, the register is read instead. If a phase doesn't end within a second, the decoder is
  given up until the next boot.

Boot-args: `hevc=0` leaves it out. `hevc_break=` is for tests: 1 fails every tenth picture, 2 has no interrupts, 4 leaves out the
caches' part.

### VideoToolbox: `AVD.videodecoder`

VideoToolbox loads its decoders from a fixed list of paths, in the daemon `videocodecd`. The file for Apple's own hardware
decoder, `/System/Library/VideoDecoders/AVD.videodecoder`, is not in this tvOS image, so ours has that name and its entry point,
`AVDRegister`. Three things about VideoToolbox, from its disassembly, make this simple:

- decoders of the same format are tried in the order of their rating, and Apple's software decoder has none;
- if a decoder refuses as a session starts, the next one is asked. **So a film the hardware can't decode plays on the
  processor, as before**;
- the classes a decoder is made of (`CMBaseClass`, `VTVideoDecoderClass`) begin with a version of 64 bits. With 32, CoreMedia
  answers -12781 and VideoToolbox quietly takes the next decoder.

Before the first film, the plug-in decodes two built-in films of five pictures and compares every pixel. If anything is wrong,
it refuses all films. A picture leaves the hardware in columns of 128 bytes.

On the serial line, `hevc:` is the kernel's and `tvpi-hevc:` the plug-in's. A film on the hardware says
`tvpi-hevc: self-test, 8 bits: 5 of 5 pictures right`, then `on the hardware`; anything else says why it is Apple's decoder.

### Pictures shown where they were decoded

A 10-bit picture of 4K is 16 MB. Copying it to a surface and again for the display, 24 times a second, is more than the Pi's
memory and processors have to spare. The decoder's columns of 128 bytes are a format the HVS reads itself, so there is no copy:

- The plug-in tells the kernel which frame is which surface's picture (`kHEVCShow`). The surface then only refers to it
  (`MiniFilmFrame`), and the display driver gives the frame's address to the HVS.
- A program that locks such a surface gets its pixels: they are copied to it at that moment. A film on the screen never is.
- A frame may be on the screen when the decoder wants its number for another picture. The number then gets other memory.
- That memory is put aside at boot, below 1 GB: 224 MB on a Pi of 4 GB, 64 MB with 2 GB, none with less (`film_mb=N`).
  Looking for so much in one piece while tvOS runs took up to half a second. If it is all in use, the surface gets its copy
  and the frame goes back to the decoder.

Two mistakes in this were found by tests. With `fb_film=0`, or when the display controller can't be used, films were black: the
processor drew the surface without fetching its pixels first. And the memory put aside was zeroed at the start but not
written back from the caches, so on a Pi zeroes could have landed on a picture later. QEMU has no caches and showed nothing;
`tools/cachecheck` did.

The `films:` lines say how many frames came `from the decoder's own memory`; the `hevc:` lines count the copies.
`hevc_copy=1` copies every picture at once.

### Testing without a Pi

`tools/hevc/model.c` is a model of the decoder. It turns the list back into a stream and has ffmpeg decode it, so a wrong
register is a wrong picture. The same model runs on the Mac (`tools/hevc/run.sh`) and in QEMU (`patches/qemu-pi4-hevc.patch`).

| Check | Result |
|---|---|
| `tools/hevc/run.sh`: 188 conformance streams and three films of ours, compared with ffmpeg and with the streams' own checksums | 176 right, 15 not for this hardware (4:2:2, 4:4:4, 12 bits, larger than 4096), none wrong |
| the same after a seek (`SEEK=7`, `SEEK=25`), and after a seek back in a film already played (`BACK=1` too) | none wrong |
| the lists and registers compared with what Linux's driver makes of the same streams | 9,720 pictures, every word the same |
| `scripts/test-video.sh`: tvOS in QEMU, five films (8 and 10 bits, H.264, 4K) | every frame right; the picture on the screen too |
| the same with a 4K screen; with every picture copied (`hevc_copy=1`); with little memory (`film_mb=32`); when the firmware's display list changes (`RPX_HVS_REWRITE_S=66`); with films drawn by the processor (`fb_film=0`) | right; only a 4K film drawn by the processor on a 4K screen is coarse (it draws 1080p), and fails the script's limit |
| the same with a tenth of the pictures failing (`hevc_break=1`) | only those pictures are missing |
| the same without interrupts (`hevc_break=2`) | every frame right |
| the same with hardware that is absent, off, wrong, dead, or dies in a film (`RPX_HEVC_MODEL=`, `hevc=0`, `RPX_HEVC_BROKEN=`) | the films play on the processor |
| the cache checker (`tools/cachecheck`) | nothing from the decoder, nor from its memory put aside; without the driver's cache maintenance (`hevc_break=4`) it reports 168 |
| JellyTV with a Jellyfin server: HEVC out of an mkv, 60 seeks back and on, the screen looked at some 20 times a second | no wrong picture, 61 sessions on the decoder |

The seeks found a fault in the model, not in the driver: after a seek back it showed plain green pictures, because
libavcodec refuses a picture whose number it holds already. The hardware has no such rule.

Two things a user meets:

- **JellyTV asks for at most 480p and 2.5 Mb/s until its Settings say more.** The server turns an HEVC film above that into
  H.264, which the processor decodes. For the hardware's sake choose 1080p.
- H.264 remains on the processor.
