# Jellyfin (JellyTV)

A client for a [Jellyfin](https://jellyfin.org) server: films, series and music. Tested in QEMU; it has not run on a real
Pi yet.

![Jellyfin: the start page](../../docs/tvos-jellyfin-home.png)
![Jellyfin: a film](../../docs/tvos-jellyfin-film.png)

- Sign in with a name and password, or with Quick Connect (a code that you enter where you are signed in already)
- Continue watching, next up, libraries and search
- Resume, sound tracks and subtitles; the server is told what was watched
- Settings: the largest picture (360p to 1080p, 480p at first), and signing out

## Keys while playing

| Key | Does |
|---|---|
| Select, Play/Pause | pause or play |
| Left, Right | 10 s back or on, further with each press in a row |
| Up, Down | sound tracks and subtitles |
| Menu | leave |

## Limits

- **No sound.** The port has no sound output yet: films are silent and music doesn't play.
- **Only H.264 plays**, decoded by the processor. The server converts everything else, and anything larger than the
  height in Settings, so it has to be allowed to transcode.
- **Text goes in on a keyboard on the screen.** Letters from a real keyboard don't reach apps yet.
- By default a Jellyfin server keeps no position for anything under 5 minutes.

The sign-in's token is kept in the keychain or, if that refuses, in the app's preferences, which anybody with the drive
can read. The password isn't kept.

## Build and install

```sh
userland/jellyfin/build.sh        # build/userland/JellyTV.app
scripts/install-apps.sh IMAGE     # all of our apps, into a disk image or a mounted tvOS root
```

To have your server filled in, put `JELLYFIN_SERVER=http://nas:8096` in `userland/local.sh` (not in git) or in the
environment.

## Files

- `main.m`: the screens
- `api.m`, `api.h`: the server's API, without UIKit
- `tests/run.sh`: builds `api.m` for the Mac. Without arguments it checks the address parser and looks for servers on the
  network; with `SERVER USER PASSWORD [HEIGHT]` it signs in and lists what would be played from where.
- The keyboard, sign-in form and player are in [`../common`](../common).

More in [section 24 of the notebook](../../docs/TVOS-BRINGUP.md#24-an-app-of-our-own-hellotv), under "JellyTV and FilesTV".
