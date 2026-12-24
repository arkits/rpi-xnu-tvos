# HEVC decoder tests

Tests for the Pi 4's HEVC decoder ([`userland/hevc`](../../userland/hevc)) that need no Pi.

`model.c` is a model of the hardware. It reads the list of register writes as the hardware would, puts a stream back
together from what the registers say, and has ffmpeg decode it. One wrong register is a wrong picture or none.

| File | What it does |
|---|---|
| `run.sh` | runs films through the driver's code and the model on the Mac, and compares every picture. About half a minute |
| `streams.sh` | fetches 188 conformance streams (87 MB) for it: each tests one corner of the format |
| `build.sh` | the model as a library for QEMU (`patches/qemu-pi4-hevc.patch`) |

```sh
brew install ffmpeg
tools/hevc/streams.sh             # once
tools/hevc/run.sh                 # SEEK=7: begins each film at the first place after packet 7 where that is possible
                                  # and BACK=1: seeks back to there, after all of the film
```

`none` in the results is a stream that the hardware doesn't decode (4:2:2, 4:4:4, 12 bits); Apple's software decoder gets those.

To test how the driver takes trouble, set for QEMU or `run.sh`:

| Variable | The model |
|---|---|
| `RPX_HEVC_SMALL=N` | runs out of memory in the first phase until it is given N MB |
| `RPX_HEVC_BROKEN=wrong` | gets four pixels of each picture wrong |
| `RPX_HEVC_BROKEN=dead` | never finishes a picture |
| `RPX_HEVC_BROKEN=dies` | never finishes one after the 60th |
