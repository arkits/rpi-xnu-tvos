#!/usr/bin/env python3
"""Key-to-screen latency of the running tvOS (QEMU): press a key, poll QEMU's screen until it changes.

usage: key-latency.py [KEY ...]   default: right left right left right left
Needs QEMU from scripts/boot-tvos.sh (build/qemu/serial.sock and m.sock) on the Home screen.
Times are host wall-clock from the key's bytes leaving to the first screendump that differs from before.
"""
import os, socket, sys, time, hashlib, functools
print = functools.partial(print, flush=True)

Q = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'build', 'qemu')
KEYS = {'up': b'\x1b[A', 'down': b'\x1b[B', 'right': b'\x1b[C', 'left': b'\x1b[D', 'select': b'\r', 'menu': b'\x1b', 'd': b'd', 'a': b'a'}

def monitor(cmd):
    s = socket.socket(socket.AF_UNIX); s.settimeout(5); s.connect(os.path.join(Q, 'm.sock'))
    try:
        s.recv(4096)                    # the monitor's greeting
    except socket.timeout:
        pass
    s.sendall(cmd.encode() + b'\n')
    time.sleep(0.05); s.close()

def screen():
    path = os.path.join(Q, 'lat.ppm')
    try: os.unlink(path)
    except FileNotFoundError: pass
    monitor('screendump ' + path)
    for _ in range(100):
        if os.path.exists(path) and os.path.getsize(path) > 1280 * 720 * 3:
            time.sleep(0.02)
            return hashlib.sha1(open(path, 'rb').read()).hexdigest()
        time.sleep(0.01)
    return None

def main():
    keys = sys.argv[1:] or ['right', 'left'] * 3
    serial = socket.socket(socket.AF_UNIX); serial.connect(os.path.join(Q, 'serial.sock'))
    results = []
    for key in keys:
        time.sleep(2.0)                     # let the last move settle
        before = screen()
        t0 = time.monotonic()
        serial.sendall(KEYS[key])
        while True:
            now = screen()
            if now != before:
                results.append(time.monotonic() - t0)
                print(f'{key:7} {results[-1] * 1000:7.0f} ms')
                break
            if time.monotonic() - t0 > 10:
                print(f'{key:7}  no change in 10 s'); break
    if results:
        results.sort()
        print(f'median {results[len(results) // 2] * 1000:.0f} ms over {len(results)} keys')

main()
