# common

What our tvOS apps share: the build, and code to use in them. Nothing here is an app.

| File | What it is |
|---|---|
| `build-app.sh` | Builds an app. An app's `build.sh` sets a few variables and sources it. |
| `make-icon.swift` | Draws the icon's layers and the Top Shelf pictures from the app's `icon.swift`. |
| `press.h` | `press_type()`: what a press means. A keyboard's arrows and Return arrive with types of their own, not the remote's. |
| `kit.m`, `kit.h` | A keyboard on the screen, a sign-in form, a choice, buttons, a dark window, and a place for a password or token. |
| `rows.m`, `rows.h` | A list with symbols. |
| `player.m`, `player.h` | A video player on AVPlayer, with controls for a remote without a touch surface. |

## `build-app.sh`

It compiles for arm64 tvOS 26, makes the asset catalog and `Info.plist`, and signs ad hoc, which the port's kernel
accepts: no developer account or provisioning profile is needed. It needs Xcode with the tvOS SDK.

| Variable | |
|---|---|
| `APP`, `BUNDLE_ID`, `DISPLAY_NAME` | the program's name, `org.rpi-xnu.` and that name, the name under the icon |
| `SCENE_DELEGATE`, `SRCS` | the scene delegate's class, the source files |
| `FRAMEWORKS`, `EXTRA_PLIST`, `CFLAGS_EXTRA`, `LIBS_EXTRA` | optional |

If there is a `userland/local.sh`, it is sourced as well. It is not in git: it is the place for the names of your own
servers (`FILES_SERVER`, `JELLYFIN_SERVER`).

## Icons

An app's icon is code: `icon.swift` beside its `build.sh` gives two background colours and one to four layers, drawn with
the helpers in `make-icon.swift`. The build makes every size from it. They follow Apple's Human Interface Guidelines for
tvOS: one simple centred shape without words, an opaque background that fills the picture, and separate layers, which tvOS
moves against each other when the icon has the focus. The Top Shelf picture is the same drawing beside the app's name.

Don't use SF Symbols or somebody else's logo in an icon; their licences don't allow it. Jellyfin's jellyfish and YouTube
Web's television are drawings of our own.

[`../hello`](../hello) is the smallest example and has the steps for a new app. [`../apps.sh`](../apps.sh) lists the apps
that the image scripts install.

## Why not the system's own

- **Keyboard:** ours also takes a real keyboard's letters. The system's own text fields weren't tried.
- **Player:** AVKit's expects a remote's touch surface. Seek with a tolerance of zero: any other stops
  `mediaplaybackd` in a file with a sound track.
- **Buttons:** the system's keep an old picture of what is behind them, or are white on white. Use `plain_button()`.
- **Keychain:** it needs the entitlements that `build-app.sh` signs in. `secret_set()` falls back to the app's preferences,
  which anybody with the drive can read.

The details are in [section 24 of the notebook](../../docs/TVOS-BRINGUP.md#24-an-app-of-our-own-hellotv).
