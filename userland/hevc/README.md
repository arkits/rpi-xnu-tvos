# AVD.videodecoder

HEVC (H.265) on the Pi 4's own decoder, for everything on tvOS that plays video: a decoder plug-in for VideoToolbox. Tested
in QEMU with a model of the hardware; it has not run on a real Pi yet.

- 8 and 10 bits, 4:2:0, up to 4096x2160: what the hardware decodes. Anything else plays as before, on the processor.
- VideoToolbox loads it from `/System/Library/VideoDecoders`, where Apple's own hardware decoder has the same name and is
  not present without Apple's hardware.
- Before the first film it decodes two short ones that are built in and compares every pixel. If the hardware gets them
  wrong, doesn't answer or isn't there, Apple's software decoder plays the films.

| File | What it does |
|---|---|
| `decoder.c` | the plug-in: VideoToolbox on one side, the kernel on the other |
| `hevc.c`, `hevc.h` | from a film's packets to what the hardware is told: parameter sets, slice headers, references |
| `registers.h` | the hardware's registers |
| `columns.h` | from the hardware's columns of pixels to lines |
| `selftest.h` | the built-in films, made by `make-selftest.sh` |

The kernel's half is
[`MiniHEVC.cpp`](https://github.com/arkits/xnu/blob/rpi4-tvos/iokit/Kernel/MiniHEVC.cpp). It owns all the memory that the
hardware touches, and checks every register and address in the list it is given.

## Build and install

```sh
userland/hevc/build.sh            # build/userland/AVD.videodecoder
scripts/install-gl.sh IMAGE       # into a disk image or a mounted tvOS root, with the graphics pieces
```

## Test

- [`tools/hevc`](../../tools/hevc) runs all of this but the plug-in itself on the Mac, over films and conformance streams.
- `scripts/test-video.sh` plays films in tvOS on QEMU, and compares every frame with ffmpeg's.

On a Pi, the kernel's log has lines with `hevc:`: how long the hardware takes for a picture, every ten seconds. The boot-arg
`hevc=0` turns the decoder off.

How it works: [section 28 of the notebook](../../docs/TVOS-BRINGUP.md#28-hevc-on-the-pi-4s-decoder).
