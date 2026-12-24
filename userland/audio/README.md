# TvpiAudio.driver

The Pi's HDMI sound for tvOS's audio server: an `AudioServerPlugIn`, which `audiomxd` loads from
`/System/Library/Audio/Plug-Ins/HAL`. Everything that plays through CoreAudio, AVFoundation or WebKit comes out of it.

- One device with the UID `HDMI`, the name by which tvOS looks for its HDMI output, and one stream: 16-bit stereo, 48 kHz.
- The volume is worked out here, on the samples; HDMI has none of its own.
- The kernel does the rest: `/dev/tvpi-audio`
  ([`bcm_hdmi_audio.c`](https://github.com/arkits/xnu/blob/rpi4-tvos/bsd/dev/arm/bcm_hdmi_audio.c)) numbers every frame. The mix for a sample time is written at that
  number, and the frame that is played now is the device's clock.

## Build and install

```sh
userland/audio/build.sh           # build/userland/TvpiAudio.driver
scripts/install-gl.sh IMAGE       # into a disk image or a mounted tvOS root, with the graphics pieces
```

## Test

`scripts/test-sound.sh` plays the Debug app's 440 Hz tone in QEMU and checks what reaches the HDMI block's FIFO. On a Pi,
`sysctl kern.tvpi_audio` says how it is going, and the kernel's log has lines with `hdmi-audio:`. The boot-arg `hdmiaudio=0`
turns the sound off.

How it works, and why the processors' clock runs at 24 MHz for it:
[section 27 of the notebook](../../docs/TVOS-BRINGUP.md#27-sound-over-hdmi).
