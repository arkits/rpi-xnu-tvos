#!/usr/bin/env python3
"""The Apple TV's identity for the loader's device tree, from the IPSW's own DeviceTree.

usage: mkidentity-tv.py dt.bin > identity.h
  dt.bin: Firmware/all_flash/DeviceTree.j42dap.im4p's payload (`ipsw img4 im4p extract`).

tvOS decides what device it runs on from the device tree (MobileGestalt above all; configd aborts
without a hardware model): the root node's model, compatible and target-type, and the /product node
(idiom "tv", product type, graphics class, ...). The loader builds a tree for the hardware we really
have and copies these properties into it. After HakiOS' arch/arm64/boot/mkidentity.py.

Properties iBoot fills in on a real device ("syscfg/...", "macaddr/...", "zeroes/...") are left out
and a few are given here instead (serial number, region, model number). The output holds Apple data:
it is generated into the loader's build directory and never committed.

The records are already in the flattened Apple device tree format: a 32-byte NUL-padded name, a 32-bit
length, the value padded to 4 bytes.
"""
import struct
import sys

ROOT_SKIP = {'name', '#address-cells', '#size-cells', 'AAPL,phandle', 'clock-frequency', 'platform-name',
             'time-stamp', 'secure-root-prefix', 'device_type'}
NODE_SKIP = {'name', 'AAPL,phandle'}
FILLED = (b'syscfg/', b'macaddr/', b'zeroes/')

ROOT_EXTRA = [
    ('platform-name', b't7000\0'),
    ('serial-number', b'RPI4TVOS0001\0'),
    ('mlb-serial-number', b'RPI4TVOSMLB00001\0'),
    ('region-info', b'LL/A\0'),
    ('model-number', b'MGY52\0'),
    ('regulatory-model-number', b'A1625\0'),
    ('country-of-origin', b'CHN\0'),
]


NVRAM_BANK_SIZE = 0x2000   # J42d's own /chosen/nvram-proxy-data size


def u32(v):
    return struct.pack('<I', v)


def nvram_header(sig, nbytes, name):
    """A CHRP NVRAM partition header (IONVRAMCHRPHandler.cpp): signature, checksum, 16-byte blocks, name."""
    h = bytearray(16)
    h[0] = sig
    blocks = nbytes // 16
    h[2], h[3] = blocks & 0xff, blocks >> 8
    h[4:4 + len(name)] = name.encode()
    total = h[0] + sum(h[2:16])
    while total > 0xff:
        total = (total & 0xff) + (total >> 8)
    h[1] = total
    return h


def nvram_image():
    """An empty but well-formed NVRAM image: an Apple header and one empty "common" partition (after HakiOS)."""
    img = bytearray(NVRAM_BANK_SIZE)
    img[0:16] = nvram_header(0x5a, 0x20, 'nvram')
    img[0x20:0x30] = nvram_header(0x70, NVRAM_BANK_SIZE - 0x20, 'common')
    img[20:24] = u32(1)                       # generation
    lo, hi = 1, 0
    for b in img[20:]:                        # Adler-32 over everything after the checksum field
        lo = (lo + b) % 65521
        hi = (hi + lo) % 65521
    img[16:20] = u32((hi << 16) | lo)
    return bytes(img)


# What iBoot reports in /chosen on a production Apple TV (A8: SHA-1 manifests, chip 0x7000), with made-up
# unit values. MobileGestalt derives the UDID from the serial, chip id, ECID and MAC addresses; the
# NVRAM properties are required by IODTNVRAM as soon as /options exists.
CHOSEN = [
    ('nvram-bank-size', u32(NVRAM_BANK_SIZE)),
    ('nvram-bank-count', u32(1)),
    ('nvram-current-bank', u32(0)),
    ('nvram-proxy-data', nvram_image()),
    ('unique-chip-id', struct.pack('<Q', 0x000A1B2C3D4E5F60)),
    ('die-id', struct.pack('<Q', 0x000A1B2C3D4E5F60)),
    ('chip-id', u32(0x7000)),
    ('board-id', u32(0x34)),
    ('crypto-hash-method', b'sha1\0'),
    ('security-domain', u32(1)),
    ('certificate-production-status', u32(1)),
    ('certificate-security-mode', u32(1)),
    ('effective-production-status-ap', u32(1)),
    ('effective-security-mode-ap', u32(1)),
    ('production-cert', u32(1)),
    ('development-cert', u32(0)),
    ('secure-boot', u32(1)),
    ('boot-manifest-hash', bytes(20)),
    ('software-behavior', bytes(16)),
    ('cs-system-policy', b'default\0'),
    ('boot-type', b'local\0'),
    ('firmware-version', b'iBoot-13822.100.68\0'),
    ('mac-address-wifi0', bytes.fromhex('02a0de000001')),
    ('mac-address-bluetooth0', bytes.fromhex('02a0de000002')),
    ('mac-address-ethernet0', bytes.fromhex('02a0de000003')),
    ('image4-supported', b''),
    ('protected-data-access', u32(1)),
    ('debug-enabled', u32(1)),
]


def parse(data, pos=0):
    nprops, nchildren = struct.unpack_from('<II', data, pos)
    pos += 8
    props = []
    for _ in range(nprops):
        name = data[pos:pos + 32].split(b'\0')[0].decode()
        length = struct.unpack_from('<I', data, pos + 32)[0] & 0x7FFFFFFF
        props.append((name, data[pos + 36:pos + 36 + length]))
        pos += 36 + ((length + 3) & ~3)
    children = []
    for _ in range(nchildren):
        child, pos = parse(data, pos)
        children.append(child)
    return (props, children), pos


def name_of(node):
    return dict(node[0]).get('name', b'').split(b'\0')[0].decode()


def records(props):
    out = bytearray()
    for name, value in props:
        assert len(name) < 32, name
        out += name.encode().ljust(32, b'\0') + struct.pack('<I', len(value)) + value
        out += b'\0' * (-len(value) % 4)
    return out


def emit(label, props):
    blob = records(props)
    print(f'/* {len(props)} properties: {", ".join(n for n, _ in props)} */')
    print(f'#define {label.upper()}_COUNT {len(props)}')
    print(f'static const unsigned char {label}[{len(blob)}] __attribute__((aligned(4))) = {{')
    for i in range(0, len(blob), 16):
        print('\t' + ' '.join(f'0x{b:02x},' for b in blob[i:i + 16]))
    print('};\n')


def main():
    root, _ = parse(open(sys.argv[1], 'rb').read())
    children = {name_of(c): c for c in root[1]}
    extra = dict(ROOT_EXTRA)
    root_props = [(n, v) for n, v in root[0] if n not in ROOT_SKIP and n not in extra and not v.startswith(FILLED)]
    root_props += ROOT_EXTRA
    product = [(n, v) for n, v in children['product'][0] if n not in NODE_SKIP and not v.startswith(FILLED)]
    print('/* Generated by tools/mkidentity-tv.py from the IPSW device tree: Apple data, do not commit. */')
    emit('identity_root', root_props)
    emit('identity_product', product)
    emit('identity_chosen', CHOSEN)


if __name__ == '__main__':
    main()
