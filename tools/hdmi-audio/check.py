#!/usr/bin/env python3
"""What QEMU's HDMI 0 was given to play (RPX_HDMI_AUDIO=FILE, patches/qemu-pi4-audio.patch): are they good IEC 60958
subframes, and what is the sound?

usage: check.py FILE [--wav OUT.wav] [--tone HZ]     --tone: fail unless that tone is most of the sound, unbroken

Checked for every subframe: the preamble (a block of 192 frames begins with 8), the parity and the channel status
(48 kHz, 16-bit PCM). Then the stretches that are not silent: how long, how loud, the strongest frequency, and the clicks
(a jump that the tone cannot make: frames lost or repeated)."""
import argparse, math, sys, wave
from array import array

STATUS = [0x04, 0x82, 0x00, 0x02, 0x02]

def main():
    p = argparse.ArgumentParser()
    p.add_argument("file"); p.add_argument("--wav"); p.add_argument("--tone", type=float)
    a = p.parse_args()
    words = array("I"); data = open(a.file, "rb").read(); words.frombytes(data[:len(data) // 8 * 8])
    if sys.byteorder != "little":
        words.byteswap()
    bad = 0; left = array("h"); right = array("h")
    for i, w in enumerate(words):
        frame, channel = i // 2 % 192, i & 1
        want = 4 if channel else 8 if frame == 0 else 2
        bit = STATUS[frame // 8] >> (frame % 8) & 1 if frame < 40 else 0
        if (w & 15) != want or bin(w >> 4).count("1") & 1 or (w >> 30 & 1) != bit or w & 0x30000ff0:
            if bad < 5:
                print(f"subframe {i} (frame {frame} of its block, channel {channel}): {w:#010x}")
            bad += 1
        s = w >> 12 & 0xffff
        (right if channel else left).append(s - 65536 if s > 32767 else s)
    print(f"{len(left)} frames, {len(left) / 48000:.2f} s; bad subframes: {bad}")
    if a.wav:
        with wave.open(a.wav, "wb") as f:
            f.setnchannels(2); f.setsampwidth(2); f.setframerate(48000)
            both = array("h", [0]) * (2 * len(right)); both[0::2] = left[:len(right)]; both[1::2] = right
            f.writeframes(both.tobytes())
    # stretches of sound: apart by 0.1 s of silence or more
    stretches = []; start = last = None
    for i, (l, r) in enumerate(zip(left, right)):
        if l or r:
            if start is None:
                start = i
            elif i - last > 4800:
                stretches.append((start, last)); start = i
            last = i
    if start is not None:
        stretches.append((start, last))
    ok = bad == 0; best = 0
    for start, end in stretches[:40]:
        part = left[start:end + 1]; n = len(part); peak = max(max(part), -min(part), 1)
        middle = part[n // 4:n // 4 + 48000]
        crossings = sum(1 for x, y in zip(middle, middle[1:]) if x < 0 <= y)
        hz = crossings * 48000 / max(len(middle), 1)
        # a sine turns at most by (2 pi f / 48000)^2 of its height from one sample to the next
        limit = peak * (2 * math.pi * max(hz, 100) / 48000) ** 2 * 1.5 + 40
        clicks = sum(1 for x, y, z in zip(part, part[1:], part[2:]) if abs(x - 2 * y + z) > limit)
        same = left[start:end + 1] == right[start:end + 1]
        print(f"  at {start / 48000:8.2f} s: {n / 48000:7.2f} s, peak {peak:5d}, about {hz:6.1f} Hz, {clicks} clicks" + (", both sides the same" if same else ""))
        if a.tone and abs(hz - a.tone) < 2 and clicks < 5:
            best = max(best, n / 48000)
    if not stretches:
        print("  silence")
    if a.tone:
        print(f"the longest unbroken {a.tone:g} Hz: {best:.2f} s"); ok = ok and best > 0.5
    print("PASS" if ok else "FAIL"); return 0 if ok else 1

sys.exit(main())
