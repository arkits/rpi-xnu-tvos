#!/usr/bin/env python3
"""Set owner/group of every file in an unmounted HFS+ image, offline.

macOS lets an ordinary user build an HFS+ image (newfs_hfs + ditto), but every
file it writes is recorded as owned by that user. This tool rewrites the
HFSPlusBSDInfo ownerID/groupID of every catalog record in place: each entry
becomes DEFAULT (0:0) unless a manifest line names it.

Manifest lines: "<uid> <gid> ./relative/path" (the output of
`find . \\( ! -uid 0 -o ! -gid 0 \\) -exec stat -f '%u %g %N' {} +` run on a
volume mounted with ownership enabled). Several manifests may be given; later
ones win.

--keep: change only the entries a manifest names and leave every other one as it is (for files
added to a volume tvOS has already run on, whose own files have their right owners).

usage: hfs-chown.py IMAGE [MANIFEST...] [--default UID:GID] [--keep] [--dry-run]
"""
import struct, sys, unicodedata

def u16(b, o): return struct.unpack_from('>H', b, o)[0]
def u32(b, o): return struct.unpack_from('>I', b, o)[0]

class Fork:
    def __init__(self, f, blksz, raw, file_id, overflow=None):
        self.f, self.blksz = f, blksz
        self.size = struct.unpack_from('>Q', raw, 0)[0]
        total = u32(raw, 12)
        self.extents = [(u32(raw, 16 + 8 * i), u32(raw, 20 + 8 * i)) for i in range(8)]
        self.extents = [e for e in self.extents if e[1]]
        have = sum(c for _, c in self.extents)
        if have < total:
            if overflow is None:
                raise SystemExit('catalog has overflow extents but no extents file')
            self.extents += overflow.lookup(file_id, have, total)

    def offset(self, pos):
        blk, rem = divmod(pos, self.blksz)
        for start, count in self.extents:
            if blk < count:
                return (start + blk) * self.blksz + rem
            blk -= count
        raise ValueError('position beyond fork')

    def read(self, pos, n):
        out = b''
        while n:
            off = self.offset(pos)
            chunk = min(n, self.blksz - pos % self.blksz)
            self.f.seek(off); out += self.f.read(chunk)
            pos += chunk; n -= chunk
        return out

    def write(self, pos, data):
        while data:
            off = self.offset(pos)
            chunk = min(len(data), self.blksz - pos % self.blksz)
            self.f.seek(off); self.f.write(data[:chunk])
            pos += chunk; data = data[chunk:]

class BTree:
    def __init__(self, fork):
        self.fork = fork
        hdr = fork.read(0, 512)
        self.node_size = u16(hdr, 32)
        self.first_leaf = u32(hdr, 24)

    def leaves(self):
        node = self.first_leaf
        while node:
            data = bytearray(self.fork.read(node * self.node_size, self.node_size))
            kind = struct.unpack_from('>b', data, 8)[0]
            assert kind == -1, 'not a leaf node'
            n = u16(data, 10)
            offs = [u16(data, self.node_size - 2 * (i + 1)) for i in range(n)]
            yield node, data, offs
            node = u32(data, 0)

    def write_node(self, node, data):
        self.fork.write(node * self.node_size, bytes(data))

class Overflow:
    def __init__(self, tree): self.tree = tree
    def lookup(self, file_id, have, total):
        exts = []
        for _, data, offs in self.tree.leaves():
            for o in offs:
                klen = u16(data, o)
                fork_type, fid, start = data[o + 2], u32(data, o + 4), u32(data, o + 8)
                if fid == file_id and fork_type == 0:
                    rec = o + 2 + klen
                    for i in range(8):
                        s, c = u32(data, rec + 8 * i), u32(data, rec + 8 * i + 4)
                        if c: exts.append((start, s, c))
        exts.sort()
        return [(s, c) for _, s, c in exts]

def norm(path):
    return unicodedata.normalize('NFD', path)

def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    opts = [a for a in sys.argv[1:] if a.startswith('--')]
    default = (0, 0)
    dry = '--dry-run' in opts
    keep = '--keep' in opts
    for o in opts:
        if o.startswith('--default='):
            u, g = o.split('=', 1)[1].split(':'); default = (int(u), int(g))
    image, manifests = args[0], args[1:]
    want = {}
    for m in manifests:
        for line in open(m, encoding='utf-8', errors='surrogateescape'):
            line = line.rstrip('\n')
            if not line: continue
            u, g, p = line.split(' ', 2)
            p = p[2:] if p.startswith('./') else p.lstrip('/')
            want[norm(p.rstrip('/'))] = (int(u), int(g))

    f = open(image, 'rb' if ('--dump' in opts or dry) else 'r+b')
    f.seek(1024); vh = f.read(512)
    sig = vh[0:2]
    if sig not in (b'H+', b'HX'):
        raise SystemExit('not an HFS+ volume (no embedded HFS wrapper support)')
    if not (u32(vh, 4) & (1 << 8)):
        raise SystemExit('volume was not cleanly unmounted')
    blksz = u32(vh, 40)
    ext_fork = Fork(f, blksz, vh[192:272], 3)
    overflow = Overflow(BTree(ext_fork))
    cat = BTree(Fork(f, blksz, vh[272:352], 4, overflow))

    # Pass 1: CNID -> (parent, name), and where each record lives.
    names, recs, links, inodes = {}, [], {}, {}
    for node, data, offs in cat.leaves():
        for o in offs:
            klen = u16(data, o)
            parent = u32(data, o + 2)
            nlen = u16(data, o + 6)
            name = data[o + 8:o + 8 + 2 * nlen].decode('utf-16-be', errors='surrogatepass')
            rec = o + 2 + klen
            rtype = struct.unpack_from('>h', data, rec)[0]
            if rtype in (1, 2):
                cnid = u32(data, rec + 8)
                names[cnid] = (parent, name.replace(':', '/') if False else name)
                recs.append((node, rec, cnid))
                if rtype == 2 and data[rec + 48:rec + 56] == b'hlnkhfs+':
                    links[cnid] = u32(data, rec + 44)      # hard link -> its iNode number
                if name.startswith('iNode') and name[5:].isdigit():
                    inodes[(parent, int(name[5:]))] = cnid

    def path(cnid):
        parts = []
        while cnid in names and cnid != 2:
            parent, name = names[cnid]
            parts.append(name.replace('/', ':'))
            cnid = parent
        return '/'.join(reversed(parts))

    # A hard link's owner lives on its iNode file in the private directory, whose number differs
    # between volumes: read and write owners through the link's own path instead.
    privdirs = {par for (par, _) in inodes}
    target = {}
    for c, n in links.items():
        for par in privdirs:
            if (par, n) in inodes: target[c] = inodes[(par, n)]
    hidden = set(target.values())
    owner = {}
    by_node = {}
    for node, rec, cnid in recs:
        by_node.setdefault(node, []).append((rec, cnid))

    if '--dump' in opts:
        # Print a manifest of every record not owned by 0:0, for copying
        # owners onto another image (mounts without root hide them).
        dumped = 0
        for node, data, offs in cat.leaves():
            for rec, cnid in by_node.get(node, []):
                owner[cnid] = (u32(data, rec + 32), u32(data, rec + 36))
        for cnid, (uid, gid) in owner.items():
            if cnid in hidden: continue
            uid, gid = owner.get(target.get(cnid), (uid, gid))
            if (uid, gid) != (0, 0):
                print(f'{uid} {gid} ./{path(cnid)}'); dumped += 1
        f.close()
        print(f'{dumped} non-root records', file=sys.stderr)
        return

    # owners by CNID; a manifest entry for a hard link sets its iNode
    changed = matched = 0
    seen = set()
    for cnid in names:
        p = norm(path(cnid))
        if p in want:
            owner[target.get(cnid, cnid)] = want[p]; matched += 1; seen.add(p)
    for node, data, offs in cat.leaves():
        dirty = False
        for rec, cnid in by_node.get(node, []):
            if cnid in links:      # a link record's "owner" fields hold its link-chain IDs
                continue
            if keep and cnid not in owner:
                continue
            uid, gid = owner.get(cnid, default)
            if (u32(data, rec + 32), u32(data, rec + 36)) != (uid, gid):
                struct.pack_into('>II', data, rec + 32, uid, gid)
                dirty = True; changed += 1
        if dirty and not dry:
            cat.write_node(node, data)
    f.close()
    missing = [p for p in want if p not in seen]
    print(f'{len(recs)} records, {changed} changed, {matched}/{len(want)} manifest entries matched')
    for p in missing[:20]:
        print('  not in image:', p)

if __name__ == '__main__':
    main()
