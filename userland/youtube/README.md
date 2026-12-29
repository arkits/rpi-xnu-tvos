# YouTube Web (TubeTV)

`youtube.com/tv`, YouTube's own page for televisions, in a full-screen WebKit view.

![YouTube Web playing Big Buck Bunny (Blender Foundation, CC BY 3.0)](../../docs/tvos-tubetv.png)

Videos play in H.264, up to 720p at 30 frames a second, in QEMU. On a real Pi the page opens and scrolls at about 60 frames a
second, but no video has played there yet. All of it was tried as a guest; signing in, which is the page's own, wasn't.

**Some videos never play here:** "This video format is not supported". YouTube sends those to televisions only with copy
protection (Widevine, PlayReady), which this app doesn't have. Its ordinary website has the one tried without it.

## Keys

| Key | Does |
|---|---|
| Arrows, Select, Play/Pause | the same on the page |
| Menu | Back on the page |
| Menu three times within two seconds | leaves the app |

## How it works

- tvOS has WebKit, but its SDK doesn't: the app loads the framework by its path and declares the few classes it uses.
- YouTube gives the television page only to a television's User-Agent, so the app sends one.
- A web view takes no remote on tvOS. Each press becomes the keyboard event that the page listens for.
- tvOS's WebKit has no Media Source, which YouTube's player needs. The app adds it: `web/mse.js` is the page's side,
  `mse.m` and `fmp4.h` take the film apart and play it with AVFoundation, in a layer under the page.
- The Pi's processor decodes H.264, so the page is told that nothing larger than 720p or faster than 30 frames is played. The
  boot-arg `exec_env=TubeTV:TUBE_MAX_HEIGHT=1080` (and `TUBE_MAX_FPS=60`) asks for more.
- A Pi has no clock. Opened before the network has set the time, the app waits for it.
- JavaScript runs without the JIT, so expect the page to be slow on a Pi (not measured).

## Build and install

```sh
userland/youtube/build.sh         # build/userland/TubeTV.app
scripts/install-apps.sh IMAGE     # all of our apps, into a disk image or a mounted tvOS root
```

To try another page or User-Agent, set them in the boot-args: `exec_env=TubeTV:TUBE_URL=...` or `TUBE_UA=...`.

## Tests

```sh
userland/youtube/tests/run.sh     # on the Mac, 20 seconds: the parser and the player, in a window behind the others
scripts/test-youtube.sh           # the same page in tvOS in QEMU; LEAVE=1: the app is left and opened again
```

More in
[section 24 of the notebook](../../docs/TVOS-BRINGUP.md#24-an-app-of-our-own-hellotv), under "DebugTV and TubeTV".
