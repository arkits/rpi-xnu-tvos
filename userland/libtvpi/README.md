# libtvpi

`libtvpi.dylib`: small fixes inside Apple's own tvOS programs, for hardware and setup that a Pi doesn't have. The kernel
adds it to the programs that need it when they start (`kern.exec_inject`). It follows HakiOS' `inject.c`.

| Program | What it does there |
|---|---|
| `backboardd` | copies each finished frame to the display with the processor, where an Apple TV has a hardware scaler; turns the keys of the serial console and USB keyboards into presses; loads [`../eagl`](../eagl) when asked to |
| `PineBoard` | reports the HDMI port as woken, since there is none to wake |
| `containermanagerd`, `lsd`, `installd` | tells them that the device has no personas, which Apple's setup would have made |
| `configd` | gives it the network's address, router and DNS server if the kernel doesn't show `en0` in IOKit; starts the [graphics test](../mesa) after boot with the boot-arg `gltest=1` |
| any, with `OS_ACTIVITY_DT_MODE` or `TVPI_XPC_TRACE` set | sends its log to the serial console |

To see an app's log: the boot-arg `exec_env=NAME:DYLD_INSERT_LIBRARIES=/usr/local/lib/libtvpi.dylib;OS_ACTIVITY_DT_MODE=YES`.

**It fits one release of tvOS:** 26.4 (23L243). Objective-C methods are replaced by name, C++ functions at their address in
that release's shared cache, after a check that the expected one is there.

## Build and install

```sh
userland/libtvpi/build.sh         # build/userland/libtvpi.dylib
```

`scripts/prepare-tvos-root.sh` puts it into a tvOS root as `/usr/local/lib/libtvpi.dylib`; `scripts/install-gl.sh` renews
it, with the graphics libraries, in a root or image that exists.

`libtvpi.m` is all of it; the comments beside each fix say why it is needed. The notebook has the stories:
[the window server](../../docs/TVOS-BRINGUP.md#10-the-window-server-drawing-without-a-gpu),
[PineBoard](../../docs/TVOS-BRINGUP.md#12-pineboard-waking-a-tv-that-has-no-hdmi-port),
[keys](../../docs/TVOS-BRINGUP.md#15-input-the-serial-console-as-a-keyboard),
[personas](../../docs/TVOS-BRINGUP.md#16-lsd-and-personas) and
[networking](../../docs/TVOS-BRINGUP.md#19-networking).
