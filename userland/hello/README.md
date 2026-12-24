# Hello (HelloTV)

The smallest tvOS app: "Hello, world" and a button that counts its presses. It shows that an app of our own builds,
installs and runs, and it is the one to copy for a new app.

![Hello](../../docs/tvos-hello-app.png)

`main.m` is the whole app: Objective-C and UIKit with the scene life cycle, and no storyboard.

## Build and install

```sh
userland/hello/build.sh                        # build/userland/HelloTV.app
TVOS_APPS=hello scripts/install-apps.sh IMAGE  # a disk image, or a mounted tvOS root; takes our other apps out
```

Without `TVOS_APPS`, `install-apps.sh` installs all of our apps. `HELLO=0` leaves only this one out.

## Make another app from it

1. Copy this directory and change the variables in `build.sh`: name, bundle ID, scene delegate, sources.
   The bundle ID has to be `org.rpi-xnu.` and the app's name.
2. Draw its icon in `icon.swift` ([how](../common#icons)).
3. Add `directory:Name` to `ALL_TVOS_APPS` in [`../apps.sh`](../apps.sh).
4. Build and install as above.

[`../common`](../common) has what the build does and code to share. What it took to get an app on the Home screen is in
[section 24 of the notebook](../../docs/TVOS-BRINGUP.md#24-an-app-of-our-own-hellotv).
