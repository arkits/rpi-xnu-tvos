#!/usr/bin/env python3
"""Trim tvOS's launchd job cache (System/Library/xpc/launchd.plist) for the Raspberry Pi.

launchd reads its jobs from this cache, not from the LaunchDaemons directory. The kernel boots with
launchd_unsecure_cache=1, so launchd takes the cache without checking launchd.plist.sig, and a changed
cache works. The first run saves the original as launchd.plist.orig; later runs start from that copy.

A job is dropped when its label or program path contains a word of DENY: daemons for hardware the Pi
does not have (Secure Enclave, Wi-Fi/Bluetooth radios, HDMI-CEC, the Siri remote's firmware), the system
watchdog (its exit panics the kernel), and those that spin or crash-loop under emulation. The deny list
started from HakiOS' userland/userland/mkjobs.py (Darwin 26); see docs/TVOS-BRINGUP.md for each one.

--verbose label,...: those jobs' unified-log messages (OS_ACTIVITY_DT_MODE) and stderr go to /dev/console,
the serial port: how a daemon says why it gives up, with no log reader on the device.

usage: trim-jobs.py ROOT [--allow word,...] [--deny word,...] [--verbose label,...] [--list]
"""
import plistlib, shutil, sys, os

DENY = [
    'watchdogd',                    # finds no watchdog kext, traps; its exit panics the kernel
    'PerfPowerServices',            # busy-loops (HakiOS); the kernel refuses it anyway (exec_deny)
    'wifid', 'WiFi', 'wifianalyticsd', 'wifip2pd', 'wifivelocityd',
    'bluetoothd', 'BTServer', 'BTLEServer', 'nearbyd',
    'nfcd', 'biometrickitd', 'pearld', 'sepd', 'seputil',
    'com.apple.fud', 'softwareupdate', 'mobile_obliterator', 'obliterat', 'restore',
    'storage_mounter', 'backupd', 'jetsamproperties', 'osanalytics', 'syncdefaultsd',
    'camerad', 'cameraispd', 'usb', 'thermalmonitord',
]

def main():
    args = sys.argv[1:]
    root = args[0]
    allow, extra, verbose, listing = [], [], [], '--list' in args
    for i, a in enumerate(args):
        if a == '--allow': allow = args[i + 1].split(',')
        if a == '--deny': extra = args[i + 1].split(',')
        if a == '--verbose': verbose = args[i + 1].split(',')
    deny = [w for w in DENY + extra if w not in allow]
    path = os.path.join(root, 'System/Library/xpc/launchd.plist')
    orig = path + '.orig'
    if not os.path.exists(orig):
        shutil.copy2(path, orig)
    data = plistlib.load(open(orig, 'rb'))
    jobs = data['LaunchDaemons']
    kept, dropped = {}, []
    for p, job in jobs.items():
        label = job.get('Label', '')
        prog = job.get('Program') or (job.get('ProgramArguments') or [''])[0]
        hay = f'{label} {prog} {p}'
        if any(w in hay for w in deny):
            dropped.append(label)
        else:
            if label in verbose:
                job.setdefault('EnvironmentVariables', {})['OS_ACTIVITY_DT_MODE'] = 'YES'
                job['StandardErrorPath'] = job['StandardOutPath'] = '/dev/console'
            kept[p] = job
    data['LaunchDaemons'] = kept
    with open(path, 'wb') as f:
        plistlib.dump(data, f, fmt=plistlib.FMT_BINARY)
    print(f'trim-jobs: {len(kept)} jobs kept, {len(dropped)} dropped')
    if listing:
        for label in sorted(dropped):
            print('  -', label)

if __name__ == '__main__':
    main()
