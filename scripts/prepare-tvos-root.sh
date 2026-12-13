#!/bin/bash
# Add what a first boot of tvOS needs to the mounted SD root (build/sd/root) and write
# build/sd/owners-extra.txt, the ownership of the files added here, for tools/hfs-chown.py.
#
# What and why (after HakiOS' Darwin 26 notes, Documentation/darwin26-boot.md):
#  - /private/var/keybags/persona.kb: usermanagerd aborts without a persona manifest, and runningboardd,
#    backboardd and the shell wait on it. An empty version-1 manifest makes it create the defaults.
#  - com.apple.migration.plist naming this build: otherwise DataMigrator runs as after an update.
#  - PreBoard's failed-boot count: PineBoard adds one at every launch and clears it only before sleep, so
#    test boots that are just switched off pile it up, and past a few PreBoard takes the screen with
#    Recovery Mode (DataMigrator asks for it). Cleared here at every update, with its RecoveryActions.
#  - com.apple.purplebuddy ForceNoBuddy (unless SETUP=1): Setup (TVSetup) needs a remote to get past its first
#    screen, and the Pi has none yet; with ForceNoBuddy BYSetupAssistantNeedsToRun() says NO and PineBoard goes
#    to the Home screen.
#  - Watchdog scales: under QEMU's TCG every app misses FrontBoard's launch watchdog (10 s).
set -euo pipefail
source "$(dirname "$0")/env.sh"
R=${1:-$RPX_ROOT/build/sd/root}
OUT=$RPX_ROOT/build/sd/owners-extra.txt
[ -f "$R/System/Library/CoreServices/SystemVersion.plist" ] || { echo "no tvOS root at $R"; exit 1; }
: > "$OUT"
own() { printf '%s %s ./%s\n' "$1" "$2" "$3" >> "$OUT"; }

BUILD=$(plutil -extract ProductBuildVersion raw "$R/System/Library/CoreServices/SystemVersion.plist")
P=private/var/mobile/Library/Preferences
mkdir -p "$R/$P" "$R/private/var/keybags"
own 0 0 private/var/keybags; chmod 700 "$R/private/var/keybags"

python3 - "$R" "$BUILD" "${SETUP:-0}" "${LITE_UI:-0}" <<'PY'
import plistlib, sys, os
root, build, setup, lite_ui = sys.argv[1], sys.argv[2], sys.argv[3] == '1', sys.argv[4] == '1'
P = os.path.join(root, 'private/var/mobile/Library/Preferences')
def put(path, d):
    with open(path, 'wb') as f:
        plistlib.dump(d, f, fmt=plistlib.FMT_BINARY)
put(os.path.join(root, 'private/var/keybags/persona.kb'),
    {'UsePersonaManifestVersion': 1, 'UsePersonaGenerationID': 1, 'UserPersonaDictionary': {}})
put(os.path.join(P, 'com.apple.migration.plist'),
    {'LastSystemVersion': build, 'DMLastMigrationResults': {'success': True, 'buildVersion': build}})
watchdogs = {'FBDisableWatchdog': True, 'BKNoWatchdogs': True, 'FBLaunchWatchdogScale': 20,
             'FBLaunchWatchdogExtensionScale': 20, 'FBLaunchWatchdogResumeScale': 20}
for domain in ('com.apple.frontboard', 'com.apple.springboard', 'com.apple.backboardd'):
    put(os.path.join(P, domain + '.plist'), watchdogs)
# Home screen apps: PineBoard (PBAppInfoPolicy) shows a system app only if it is in the "programming guide" it
# downloads from Apple, unless the app is exempt (Photos, Settings, Computers). With no network or Apple ID the
# guide never comes, so only those were shown. EnforceProvisioningOnSystemApps NO turns the check off;
# TVAppEnabledOverride exempts the TV app too.
put(os.path.join(P, 'com.apple.PineBoard.plist'),
    dict(watchdogs, EnforceProvisioningOnSystemApps=False, TVAppEnabledOverride=True))
put(os.path.join(P, 'com.apple.coremedia.plist'), {'wirelessdisplay_max_count': 0})
buddy = os.path.join(P, 'com.apple.purplebuddy.plist')
if setup:
    if os.path.exists(buddy):
        os.remove(buddy)
else:
    put(buddy, {'ForceNoBuddy': True, 'SetupDone': True, 'SetupFinishedAllSteps': True})
# LITE_UI=1: Reduce Transparency and Reduce Motion, for fewer blurs and animations in CoreAnimation's software
# renderer. Measured, it did not raise the frame rate on QEMU (docs/TVOS-BRINGUP.md, 17), so it is off by default.
# Merged into what tvOS keeps there; without LITE_UI=1 the two keys are taken out again.
ax = os.path.join(P, 'com.apple.Accessibility.plist')
try:
    axd = plistlib.load(open(ax, 'rb'))
except (FileNotFoundError, plistlib.InvalidFileException):
    axd = {}
for key in ('EnhancedBackgroundContrastEnabled', 'ReduceMotionEnabled'):
    if lite_ui:
        axd[key] = True
    else:
        axd.pop(key, None)
put(ax, axd)
print('prepare-tvos-root: build', build)
PY
chmod 600 "$R/private/var/keybags/persona.kb"; own 0 0 private/var/keybags/persona.kb
for f in com.apple.Accessibility com.apple.migration com.apple.frontboard com.apple.springboard com.apple.backboardd com.apple.PineBoard com.apple.coremedia; do
  own 501 501 "$P/$f.plist"
done
[ "${SETUP:-0}" = 1 ] || own 501 501 "$P/com.apple.purplebuddy.plist"
# libtvpi.dylib: our fixes inside Apple's daemons (userland/libtvpi; the kernel inserts it, kern.exec_inject)
"$RPX_ROOT/userland/libtvpi/build.sh" "$RPX_ROOT/build/userland/libtvpi.dylib" >/dev/null
mkdir -p "$R/usr/local/lib"; cp "$RPX_ROOT/build/userland/libtvpi.dylib" "$R/usr/local/lib/"
own 0 0 usr/local/lib/libtvpi.dylib
# Mesa's OpenGL ES and its test, if scripts/build-mesa.sh has built them (libtvpi starts the test once after a boot)
if [ -f "$RPX_ROOT/build/userland/libOSMesa.8.dylib" ] && [ -f "$RPX_ROOT/build/userland/tvpi-gltest" ]; then
  mkdir -p "$R/usr/local/bin"
  cp "$RPX_ROOT/build/userland/libOSMesa.8.dylib" "$R/usr/local/lib/"; own 0 0 usr/local/lib/libOSMesa.8.dylib
  cp "$RPX_ROOT/build/userland/tvpi-gltest" "$R/usr/local/bin/"; own 0 0 usr/local/bin/tvpi-gltest
  # the window server on OpenGL ES (userland/eagl): there, and used only with the boot-arg exec_env=backboardd:TVPI_GL=...
  "$RPX_ROOT/userland/eagl/build.sh" "$RPX_ROOT/build/userland/libtvpi-gl.dylib" >/dev/null 2>&1
  cp "$RPX_ROOT/build/userland/libtvpi-gl.dylib" "$R/usr/local/lib/"; own 0 0 usr/local/lib/libtvpi-gl.dylib
fi
# HelloTV.app: an app of our own (userland/hello), in /Applications beside Apple's. HELLO=0 leaves it out.
rm -rf "$R/Applications/HelloTV.app"
if [ "${HELLO:-1}" = 1 ]; then
  "$RPX_ROOT/userland/hello/build.sh" "$RPX_ROOT/build/userland/HelloTV.app" >/dev/null 2>&1
  cp -R "$RPX_ROOT/build/userland/HelloTV.app" "$R/Applications/"
  (cd "$R" && find Applications/HelloTV.app) | while read -r f; do own 0 0 "$f"; done
fi
# PreBoard's failed-boot count and recovery record (see above)
rm -f "$R/private/var/mobile/Library/Caches/com.apple.PreBoard/BootCount" \
      "$R/private/var/mobile/Library/Caches/com.apple.PreBoard/RecoveryActions"

# The Bluetooth audio HAL plugin: with no bluetoothd (trim-jobs.py) it looks up com.apple.BTAudioHALPlugin.xpc
# again at once for ever, some 220 times a second, and audiomxd and launchd keep a processor and a half busy
# (docs/TVOS-BRINGUP.md, 17). Moved out of Plug-Ins/HAL, where coreaudio loads plugins from; BT_AUDIO=1 puts it back.
HAL=$R/System/Library/Audio/Plug-Ins
if [ "${BT_AUDIO:-0}" = 1 ]; then
  [ -d "$HAL/HAL.disabled/BTAudioHALPlugin.driver" ] && mv "$HAL/HAL.disabled/BTAudioHALPlugin.driver" "$HAL/HAL/"
elif [ -d "$HAL/HAL/BTAudioHALPlugin.driver" ]; then
  mkdir -p "$HAL/HAL.disabled"; mv "$HAL/HAL/BTAudioHALPlugin.driver" "$HAL/HAL.disabled/"
fi

# LaunchServices' database, if an earlier boot saved one with only the apps that need no data container (7 of the
# 54 in /Applications: the Home screen then had Photos and Settings only). lsd asked MobileInstallation for each
# app's data container per persona, and with no personas on this kernel none was made, so the others were dropped
# without an error; libtvpi now tells lsd and installd the device has no personas (docs/TVOS-BRINGUP.md, 23). A
# store without the Music app is such a one: it is removed, and lsd rebuilds it at the next boot (a few seconds).
# So is one without HelloTV when HelloTV is installed: lsd doesn't notice a new app in /Applications by itself.
for meta in "$R"/private/var/containers/Data/System/*/.com.apple.mobile_container_manager.metadata.plist; do
  [ "$(plutil -extract MCMMetadataIdentifier raw "$meta" 2>/dev/null)" = com.apple.lsd ] || continue
  C=$(dirname "$meta")/Library/Caches
  # mode 000 on the device, and macOS honours it here: the parent first, in its own chmod, then Caches
  chmod u+rwx "$(dirname "$C")" && chmod u+rwx "$C" || continue
  stale() {
    ! grep -q -a 'com.apple.TVMusic' "$C"/com.apple.LaunchServices-*.csstore && return 0
    [ -d "$R/Applications/HelloTV.app" ] && ! grep -q -a 'org.rpi-xnu.HelloTV' "$C"/com.apple.LaunchServices-*.csstore
  }
  if ls "$C"/com.apple.LaunchServices-*.csstore >/dev/null 2>&1 && stale; then
    rm -f "$C"/*com.apple.LaunchServices-*.csstore && echo "LaunchServices database without the Home screen apps removed: lsd rebuilds it"
  fi
  chmod 000 "$C" "$(dirname "$C")"
done

# Files macOS leaves on a volume it mounted
rm -rf "$R/.fseventsd" "$R/.Spotlight-V100" "$R/.Trashes" 2>/dev/null || true
echo "extra ownership: $(wc -l < "$OUT") entries in $OUT"
