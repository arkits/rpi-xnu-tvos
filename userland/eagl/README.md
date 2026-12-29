# eagl

`libtvpi-gl.dylib`: draws tvOS's screen with OpenGL ES, on the Pi 4's GPU. tvOS 26.4's window server only uses Metal, and
the Pi has no Metal driver, so without this the processor draws everything.

It is loaded into `backboardd` by [`../libtvpi`](../libtvpi), makes the window server use the OpenGL ES renderer that
QuartzCore still has, and passes its calls to [Mesa](../mesa).

It is off unless the boot-args ask for it with `exec_env=backboardd:TVPI_GL=...`:

| `TVPI_GL` | Who draws |
|---|---|
| `1` | the GPU, if a test picture comes out right; otherwise the processor, as before |
| `force` | the GPU, without the test picture |
| `software` | Mesa on the processor (slow; for tests in QEMU) |
| `0` or not set | Apple's software renderer |

On the serial console, `G` starts `backboardd` again without OpenGL ES and `g` with it. If `backboardd` was already started
twice with it in one boot, the third start is without.

## Files

| File | |
|---|---|
| `eagl.c` | stands behind Apple's `EAGLContext` |
| `eagl_slots.txt`, `mkeagl.py` | the table of functions that CoreAnimation calls, and the script that makes it |
| `gl_osmesa.c`, `board/gl.h` | the way to Mesa |
| `window_server.c` | the changes to QuartzCore in `backboardd`'s memory; each only if the code there is tvOS 26.4's (23L243) |
| `later.h` | keeps a picture's draws until it is complete and makes them in an order that needs few passes (`gllater=0`: off) |
| `boxes.h` | which parts of a frame have to be copied |
| `glprof.c`, `glprof.h` | a sampling profiler of the drawing thread (boot-arg `glprof=1`) |
| `test/boxes_test.c` | the test of `boxes.h` |

## Build, install, test

```sh
scripts/build-mesa.sh             # first: Mesa
userland/eagl/build.sh            # build/userland/libtvpi-gl.dylib
scripts/install-gl.sh IMAGE       # with Mesa and libtvpi, into a disk image or a mounted tvOS root
scripts/test-wsgl.sh              # the Home screen in QEMU, drawn by Mesa on the processor
scripts/test-boxes.sh             # boxes.h, on the Mac
```

QEMU can't show whether the GPU draws the right thing: its model of the GPU draws nothing.

`eagl.c` and most of its helpers come from
[HakiOS](https://github.com/oosexgang/hakios-xnu-kernel), under the Apple Public Source License 2.0; changes to `eagl.c` are
marked `tvpi:`. The whole story is in [section 25 of the notebook](../../docs/TVOS-BRINGUP.md#25-the-pi-4s-gpu).
