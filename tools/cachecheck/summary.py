#!/usr/bin/env python3
"""cachecheck's reports by kind and by the kernel functions of the access and of the write. usage: summary.py LOG"""
import bisect, collections, re, subprocess, sys
K = 'src/xnu-on-pi/xnu/BUILD/obj/DEVELOPMENT_ARM64_BCM2711/kernel.development.bcm2711'
syms = sorted((int(p[0], 16), p[2]) for p in (l.split() for l in subprocess.run(['xcrun', 'nm', '-n', K], capture_output=True, text=True).stdout.splitlines()) if len(p) == 3 and p[1] in 'tTsS')
at = [a for a, _ in syms]
def name(pc):
    if pc == 0: return '-'
    if pc < 1 << 63: return 'user %#x' % (pc >> 12 << 12) if pc < 0x180000000 else 'user (shared cache)'
    i = bisect.bisect_right(at, pc) - 1
    return subprocess.run(['c++filt', '_' + syms[i][1].lstrip('_')], capture_output=True, text=True).stdout.strip()[:60]
import functools; name = functools.lru_cache(None)(name)
c, ex = collections.Counter(), {}
for l in open(sys.argv[1]):
    m = re.match(r'(\S+)\s+cpu\d+ EL(\d) pc=(\w+) va=(\w+) pa=(\w+) \| written by cpu\d+ pc=(\w+) va=(\w+).*last clean pc=(\w+)', l)
    if not m: print(l.rstrip()); continue
    k = (m[1], 'device' if m[1].startswith('DEV') and int(m[3], 16) == 0 else name(int(m[3], 16)), name(int(m[6], 16)), name(int(m[8], 16)))
    c[k] += 1; ex.setdefault(k, (m[4], m[5], m[7]))
for k, n in c.most_common(): print('%4d %-13s by %-44s written by %-44s last clean %s  e.g. va %s pa %s written at %s' % ((n,) + k + ex[k]))
