# mesa

What it takes to run [Mesa](https://mesa3d.org) 25.0.7, and its driver for the Pi 4's GPU (Broadcom V3D 4.2), on tvOS. It
gives the port OpenGL ES 3, which [`../eagl`](../eagl) uses to draw the screen. Mesa itself isn't here: the build downloads
it.

| | |
|---|---|
| `v3d-darwin.patch` | the changes to Mesa: the `v3d` driver on Darwin, and OpenGL ES through Mesa's off-screen interface (OSMesa) |
| `tvpi-drm/` | a stand-in for Linux's libdrm: Mesa's requests become calls to the kernel's GPU driver, `MiniV3D` |
| `gltest/` | `tvpi-gltest`: draws, reads the pixels back and checks them, and times frames |

## Build, install, test

```sh
scripts/build-mesa.sh                      # build/userland/libOSMesa.8.dylib and tvpi-gltest
scripts/install-gl.sh IMAGE                # into a disk image or a mounted tvOS root
GL_SOFTWARE=1 scripts/test-gl.sh IMAGE     # in QEMU, with Mesa's software driver: has to PASS
scripts/test-gl.sh IMAGE                   # in QEMU, with v3d: tests the way to the kernel only
```

QEMU's model of the GPU ends the jobs and draws nothing, so in the last one the pixels are wrong and `gltest` itself says
FAIL. Whether the GPU draws the right thing only a Pi can say: boot it with the
boot-arg `gltest=1` and look for the `gltest:` lines on the serial console.

To change Mesa, edit `deps/mesa/mesa-25.0.7`, which is a git repository of its own, and write its `git diff` to
`v3d-darwin.patch`. Edit `tvpi-drm` here, not Mesa's copy of it.

The kernel's side and the results are in [section 25 of the notebook](../../docs/TVOS-BRINGUP.md#25-the-pi-4s-gpu).
