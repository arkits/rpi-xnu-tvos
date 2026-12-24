# Jellyfin (JellyTV)

A client for a [Jellyfin](https://jellyfin.org) server: films, series and music. Tested in QEMU; it has not run on a real
Pi yet.

![Jellyfin: the start page](../../docs/tvos-jellyfin-home.png)
![Jellyfin: a film](../../docs/tvos-jellyfin-film.png)

- Sign in with a name and password, or with Quick Connect (a code that you enter where you are signed in already)
- Several servers: Settings > Servers adds one, switches between them, changes an address or forgets one
- Continue watching, next up, libraries and search
- Resume, sound tracks and subtitles; the server is told what was watched
- Settings: the largest picture (360p to 1080p, 480p at first), and signing out
  - with 480p also at most 2.5 Mb/s: what is more the server converts to H.264. For films in HEVC on the Pi 4's decoder choose 1080p

## Keys while playing

| Key | Does |
|---|---|
| Select, Play/Pause | pause or play |
| Left, Right | 10 s back or on, further with each press in a row |
| Up, Down | sound tracks and subtitles |
| Menu | leave |

## Limits

- **Sound** comes out of HDMI. It was tested in QEMU with the Files app, not yet on a Pi. The volume is the TV's.
- **H.264 and HEVC play as they are**, HEVC on the Pi 4's own decoder. The server converts everything else, HDR, and
  anything larger than the height in Settings, so it has to be allowed to transcode.
- **Text goes in on a keyboard on the screen,** with the arrows or by typing on a USB keyboard.
- By default a Jellyfin server keeps no position for anything under 5 minutes.

The sign-in's token is kept in the keychain or, if that refuses, in the app's preferences, which anybody with the drive
can read. The password isn't kept.

## Build and install

```sh
userland/jellyfin/build.sh        # build/userland/JellyTV.app
scripts/install-apps.sh IMAGE     # all of our apps, into a disk image or a mounted tvOS root
```

## Servers

The address is typed in the app: a name (`nas`), an address (`192.168.1.20`) or a URL (`https://films.example.org/jelly`).
Without a scheme it means `http` and port 8096. Servers that answer on the network are listed by themselves. If a server
gets another address, change it under Edit a server: it is asked who it is, and the sign-in stays if it is the same one.

To have a server filled in from the start, put `JELLYFIN_SERVER=http://nas:8096` in `userland/local.sh` (not in git) or in the
environment.

## Files

- `main.m`: the screens
- `api.m`, `api.h`: the server's API, without UIKit
- `tests/run.sh`: builds `api.m` for the Mac. Without arguments it checks the address parser and looks for servers on the
  network; with `SERVER USER PASSWORD [HEIGHT]` it signs in and lists what would be played from where.
- The keyboard, sign-in form and player are in [`../common`](../common).

More in [section 24 of the notebook](../../docs/TVOS-BRINGUP.md#24-an-app-of-our-own-hellotv), under "JellyTV and FilesTV".
