# Files (FilesTV)

A viewer for the files on SMB servers: Windows, Samba, a NAS. It only reads. Tested in QEMU; it has not run on a real Pi
yet.

![Files: a share](../../docs/tvos-files.png)

Servers are found by Bonjour, or you add one in the app: Add a server takes an address like `smb://nas`, `192.168.1.20` or
`smb://nas/films` (to go straight to one share), a user name and a password; without them you are a guest. Edit a server
changes all of that, or forgets the server. "Save without connecting" is for one that is off at the moment.

| Kind | Opens |
|---|---|
| Pictures | JPEG, PNG, GIF, WebP, BMP, TIFF, HEIC |
| Text | plain text, Markdown, logs, subtitles, source files and the like |
| PDF | yes |
| Video | MP4, M4V and MOV with H.264 or HEVC |
| Sound | MP3, M4A, WAV and others that tvOS plays |
| WebM, MKV, AVI and others | no: tvOS has no decoder for them |

## Keys

| Where | Key | Does |
|---|---|---|
| Servers | Play/Pause | edit the server, or forget it |
| Pictures | Left, Right | the one before or after |
| Pictures | Select | shows or hides the name |
| Pictures | Play/Pause | slideshow, 6 seconds each |
| Video | Select, Play/Pause | pause or play |
| Video | Left, Right | 10 s back or on, further with each press in a row |
| Video | Up, Down | sound tracks and subtitles |
| Everywhere | Menu | back |

## Limits

- **Sound** comes out of HDMI. It was tested in QEMU, not yet on a Pi. The volume is the TV's.
- **Text goes in on a keyboard on the screen,** with the arrows or by typing on a USB keyboard.
- The password is kept in the keychain or, if that refuses, in the app's preferences, which anybody with the drive can read.

## Build and install

```sh
userland/files/build.sh           # build/userland/FilesTV.app; the first time, downloads and builds libsmb2
scripts/install-apps.sh IMAGE     # all of our apps, into a disk image or a mounted tvOS root
```

To have a server in the list from the start, put `FILES_SERVER=smb://nas` in `userland/local.sh` (not in git) or in the
environment.

## Files

- `main.m`: servers, shares and folders
- `viewer.m`: pictures, text, PDFs and the player's data
- `smb.m`: SMB through [libsmb2](https://github.com/sahlberg/libsmb2) 7.0.0 (LGPL 2.1), linked statically
- `find.m`: addresses and Bonjour names
- `build-smb2.sh`: builds libsmb2 with its own AES in C. The Pi 4 has no AES instructions, and Apple's library uses them.
- `tests/run.sh`: builds `smb.m` and `find.m` for the Mac. Without arguments it checks the name parser; `find NAME`,
  `ls ...` and `cat ...` try a real server ([`tests/smb-test.m`](tests/smb-test.m) has the arguments).
- The keyboard, sign-in form and player are in [`../common`](../common).

More in [section 24 of the notebook](../../docs/TVOS-BRINGUP.md#24-an-app-of-our-own-hellotv), under "JellyTV and FilesTV".
