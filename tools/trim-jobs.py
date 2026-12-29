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

--full: keep the LEAN jobs (Apple ID, iCloud, Siri, analytics services) as well.

usage: trim-jobs.py ROOT [--full] [--allow word,...] [--deny word,...] [--verbose label,...] [--list]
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
    # software updates, without softwareupdated (above): some 20 hours after the start these two ask each other about 200
    # times a second without end: 1.4 processors and a log written to the stick all the time (seen on the Pi)
    'tvosupdated', 'sucontrollerd',
]

# Lean (the default; --full keeps them): services of an Apple ID, iCloud, Siri and analytics, with no account,
# network or use on the Pi, that spin under emulation. Measured with the kernel's top (ustacks=top) on the idle
# Home screen: all four processors busy, imagent 120-210%, parsecd 80-90%, homed 30-45% (docs/TVOS-BRINGUP.md, 17).
LEAN = [
    'com.apple.imagent', 'com.apple.identityservicesd', 'com.apple.parsecd', 'com.apple.homed',
    'com.apple.analyticsd', 'com.apple.audioanalyticsd', 'com.apple.geoanalyticsd', 'com.apple.itunescloudd',
    'com.apple.transparencyd', 'com.apple.swtransparencyd', 'com.apple.telephonyutilities.callservicesd',
    'com.apple.assistantd', 'com.apple.SiriRequestService', 'com.apple.SiriHeadlessService',
    # iCloud Private Relay and network extensions' proxy: on the Pi, 135-145% for some 40 s once Ethernet has a lease,
    # while the Home screen scrolled at 4-11 frames a second (few of it the crypto traps: ~1000 a second)
    'com.apple.networkserviceproxy',
    # The first minute after a start, when all four of the Pi's processors are busy (tvpi_top=1): Siri's speech and
    # shortcuts, fitness, HomePod, AirPods and Bluetooth, trials, reports to Apple, updates of accessories
    'com.apple.corespeechd', 'com.apple.siriactionsd', 'com.apple.siriknowledged', 'com.apple.fitcore',
    'com.apple.homepodsettingsd', 'com.apple.homehubd', 'com.apple.cloudpaird', 'com.apple.bluetoothuserd',
    'com.apple.StatusKitAgent', 'com.apple.triald', 'com.apple.rtcreportingd', 'com.apple.diagnosticspushd',
    'com.apple.OTACrashCopier', 'com.apple.accessoryupdaterd', 'com.apple.uarpassetmanagerd',
    'com.apple.replicatord', 'com.apple.cmio.ContinuityCaptureAgent', 'com.apple.ap.adprivacyd',
    # and those that look through photos, films and what was done, or keep language models, when the machine is idle or
    # a while after the start (mediaanalysisd alone: 69% of a processor for tens of seconds)
    'com.apple.photoanalysisd', 'com.apple.mediaanalysisd', 'com.apple.knowledgeconstructiond',
    'com.apple.intelligenceplatformd', 'com.apple.modelcatalogd', 'com.apple.modelmanagerd',
    'com.apple.generativeexperiencesd',
]

def main():
    args = sys.argv[1:]
    root = args[0]
    allow, extra, verbose, listing = [], [], [], '--list' in args
    full = '--full' in args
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
        if any(w in hay for w in deny) or (not full and label in LEAN and label not in allow):
            dropped.append(label)
        else:
            if label in verbose:
                job.setdefault('EnvironmentVariables', {})['OS_ACTIVITY_DT_MODE'] = 'YES'
                job['StandardErrorPath'] = job['StandardOutPath'] = '/dev/console'
            kept[p] = job
    data['LaunchDaemons'] = kept
    new = plistlib.dumps(data, fmt=plistlib.FMT_BINARY)
    same = open(path, 'rb').read() == new
    if not same:
        with open(path, 'wb') as f:
            f.write(new)
    print(f'trim-jobs: {len(kept)} jobs kept, {len(dropped)} dropped' + (': the same as before' if same else ''))
    if listing:
        for label in sorted(dropped):
            print('  -', label)

if __name__ == '__main__':
    main()
