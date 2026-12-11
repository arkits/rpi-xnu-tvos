#!/usr/bin/env python3
"""A remote for the running tvOS (QEMU raspi4b): keys typed here go in on its serial port.

The kernel hands them to /dev/tvpi-keys and libtvpi in backboardd sends them as HID keyboard events
(docs/TVOS-BRINGUP.md, section 15). Run it in a terminal while scripts/boot-tvos.sh runs:

    arrows / w a s d   move the focus        Return    select
    Esc / Backspace    Menu (back)          h         Home
    space              play/pause           q / Ctrl-C  quit this remote (tvOS keeps running)
"""
import os, socket, sys, termios, tty, select

SOCK = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "build", "qemu", "serial.sock")

def main():
    try:
        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        s.connect(SOCK)
    except OSError as e:
        sys.exit(f"cannot connect to {SOCK}: {e} (is QEMU running? scripts/boot-tvos.sh)")
    print(__doc__.split("\n\n", 2)[2].rstrip() + "\n")
    fd = sys.stdin.fileno()
    saved = termios.tcgetattr(fd)
    names = {b"\x1b[A": "up", b"\x1b[B": "down", b"\x1b[C": "right", b"\x1b[D": "left", b"\r": "select",
             b"\n": "select", b"\x1b": "menu", b"\x7f": "menu", b"h": "home", b" ": "play/pause",
             b"w": "up", b"s": "down", b"a": "left", b"d": "right"}
    try:
        tty.setraw(fd)
        while True:
            r, _, _ = select.select([fd, s], [], [])
            if s in r:
                if not s.recv(65536):           # the serial port's output (the kernel's log): dropped
                    break
            if fd in r:
                data = os.read(fd, 16)
                if data in (b"q", b"\x03", b"\x04"):
                    break
                s.sendall(data)
                sys.stdout.write(f"\r{names.get(data, repr(data)):12}\r")
                sys.stdout.flush()
    finally:
        termios.tcsetattr(fd, termios.TCSADRAIN, saved)
        print("\nremote closed")

if __name__ == "__main__":
    main()
