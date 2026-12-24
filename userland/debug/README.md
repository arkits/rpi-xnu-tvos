# Debug (DebugTV)

What the Pi and tvOS on it are doing, and tests of the buttons and the screen. The list is on the left; the page in focus
is on the right and is refreshed every second.

![Debug: sensors](../../docs/tvos-debug-sensors.png)
![Debug: the button test](../../docs/tvos-debug-buttons.png)

| Page | Shows | Select |
|---|---|---|
| System | the system and the board | |
| Sensors | SoC temperature, clock and throttling | loads every processor, or stops |
| CPU & Memory | processors and memory | the same |
| Network | interfaces and addresses | tests DNS, HTTPS and the download speed |
| Sound | the audio route | plays a tone of 440 Hz for 2 seconds |
| Video & Web | video decoders and WebKit | decodes the test films, every frame checked; then Films: plays them |
| Controllers | game controllers | |
| Buttons | | starts the test: every press, how long it was, its HID usage |
| Screen | | starts the test: colour bars, gradients, edges, one-pixel lines, plain colours, motion |

In a test, Menu twice within a second leaves. In the screen test, Left and Right change the pattern and Select hides the
caption. The motion pattern counts the app's display ticks; the window server may show fewer frames than that.

## Good to know

- The sensors come from the kernel's `kern.tvpi_board` sysctl. A kernel without it: the page says so. In QEMU the values
  are the emulator's.
- A key from the serial console is a tap of about 30 ms. A USB keyboard's keys are held as long as you hold them.

## Build and install

```sh
userland/debug/build.sh           # build/userland/DebugTV.app
scripts/install-apps.sh IMAGE     # all of our apps, into a disk image or a mounted tvOS root
```

## Files

- `main.m`: the list, the button test and the screen test
- `video.m`, `video.h`: the video tests. `make-clips.sh` makes their films with ffmpeg (without it the app has none);
  `DEBUG_FILMS="URL URL"` in the app's environment plays others.
- `pages.m`, `pages.h`: the pages of text. To add one, write a function that returns its text and add it to `debug_pages()`.
