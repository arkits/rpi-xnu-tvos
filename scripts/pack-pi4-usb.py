#!/usr/bin/env python3
"""Combine the FAT32 boot disk and raw HFSX root for the Pi 4 USB transport."""
from pathlib import Path
import argparse
import os
import struct

parser = argparse.ArgumentParser(description=__doc__)
for name in ('boot', 'root', 'output'):
    parser.add_argument(name, type=Path)
args = parser.parse_args()
start = 524288
size = args.root.stat().st_size
if args.boot.stat().st_size != start * 512 or size % 512 or size // 512 + start >= 2**32:
    parser.error('expected 256 MiB boot disk and sector-aligned MBR-sized root')

def sparse_copy(src, dst):
    while chunk := src.read(1024 * 1024):
        if chunk.count(0) == len(chunk):
            dst.seek(len(chunk), os.SEEK_CUR)
        else:
            dst.write(chunk)

with args.boot.open('rb') as boot, args.root.open('rb') as root:
    mbr = bytearray(boot.read(512))
    if (mbr[510:] != b'\x55\xaa' or mbr[450] != 12 or any(mbr[462:510])
            or sum(struct.unpack_from('<II', mbr, 454)) != start):
        parser.error('expected one FAT32 LBA partition ending at 256 MiB')
    root.seek(1024)
    header = root.read(512)
    block, count = struct.unpack_from('>II', header, 40)
    if header[:2] != b'HX' or block * count != size:
        parser.error('root must be a whole HFSX volume')
    root.seek(0)
    mbr[440:444] = b'RPUX'
    struct.pack_into('<B3sB3sII', mbr, 462, 0, b'\xfe\xff\xff', 0xaf,
                     b'\xfe\xff\xff', start, size // 512)
    with args.output.open('xb') as out:
        out.write(mbr)
        sparse_copy(boot, out)
        sparse_copy(root, out)
        out.truncate()
