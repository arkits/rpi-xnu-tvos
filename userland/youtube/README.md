# YouTube Web (TubeTV)

`youtube.com/tv`, YouTube's own page for televisions, in a full-screen WebKit view.

![YouTube Web playing Big Buck Bunny (Blender Foundation, CC BY 3.0)](../../docs/tvos-tubetv.png)

**Most videos don't play.** Browsing works, but 4 of the 5 videos tried said "This video format is not supported". tvOS's
WebKit is built without Media Source, so YouTube can only send a plain 640x360 H.264 MP4, and has one for few videos.
There is no sound either: the port has no sound output yet.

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
- JavaScript runs without the JIT, so expect the page to be slow on a Pi (not measured).

## Build and install

```sh
userland/youtube/build.sh         # build/userland/TubeTV.app
scripts/install-apps.sh IMAGE     # all of our apps, into a disk image or a mounted tvOS root
```

To try another page or User-Agent, set them in the boot-args: `exec_env=TubeTV:TUBE_URL=...` or `TUBE_UA=...`.

`main.m` is the whole app. More in
[section 24 of the notebook](../../docs/TVOS-BRINGUP.md#24-an-app-of-our-own-hellotv), under "DebugTV and TubeTV".
