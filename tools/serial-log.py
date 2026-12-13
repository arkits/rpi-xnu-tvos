#!/usr/bin/env python3
"""Log a Pi's UART (115200 8N1) to a file, with arrival times. Reopens the adapter if it is unplugged.
usage: serial-log.py [DEV] [LOG]"""
import os, sys, termios, time, select
dev = sys.argv[1] if len(sys.argv) > 1 else '/dev/cu.usbserial-0001'
log = sys.argv[2] if len(sys.argv) > 2 else 'build/pi-serial.log'

def open_port():
    fd = os.open(dev, os.O_RDONLY | os.O_NOCTTY | os.O_NONBLOCK)
    a = termios.tcgetattr(fd)
    a[0] = 0; a[1] = 0; a[2] = termios.CS8 | termios.CREAD | termios.CLOCAL; a[3] = 0
    a[4] = a[5] = termios.B115200
    termios.tcsetattr(fd, termios.TCSANOW, a)
    return fd

t0 = time.time()
with open(log, 'ab', buffering=0) as out:
    def note(msg):
        out.write(b'\n=== %s %s ===\n' % (msg.encode(), time.strftime('%H:%M:%S').encode()))
    fd, line_start = None, True
    while True:
        if fd is None:
            try:
                fd = open_port(); note('serial-log: port open')
            except OSError:
                time.sleep(1); continue
        try:
            r, _, _ = select.select([fd], [], [], 1)
            data = os.read(fd, 4096) if r else b''
        except BlockingIOError:
            continue
        except OSError:
            os.close(fd); fd = None; note('serial-log: adapter gone'); continue
        stamped = b''
        for b in data:
            if line_start:
                stamped += b'[%7.2f] ' % (time.time() - t0)
            stamped += bytes([b])
            line_start = b == 10
        if stamped:
            out.write(stamped)
