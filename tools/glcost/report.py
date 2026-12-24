#!/usr/bin/env python3
"""What glcost.c counted, by GL call and by function. usage: report.py OUTDIR [functions to show]
Cycles are an estimate for a Cortex-A72 at 1.5 GHz: 1 an instruction, 13 a miss that hits the L2, 200 one that does not,
30 a TLB walk. Good for comparing two builds and for finding what is dear; not a promise."""
import bisect, collections, re, subprocess, sys
out, most = sys.argv[1], int(sys.argv[2]) if len(sys.argv) > 2 else 45
serial = open(out + '/serial.log', errors='replace').read()
at = re.search(r'libtvpi-gl at (0x[0-9a-f]+), Mesa at (0x[0-9a-f]+)', serial)
tables = []
def table(name, base, lines):
    syms = sorted((int(a, 16), n) for a, n in lines)
    tables.append((name, base, [a for a, _ in syms], [n for _, n in syms]))
def nm(path):
    for l in subprocess.run(['xcrun', 'nm', '-n', path], capture_output=True, text=True).stdout.splitlines():
        p = l.split()
        if len(p) == 3 and p[1] in 'tTsS':
            yield p[0], p[2].lstrip('_')
table('Mesa', int(at[2], 16), (l.split()[:2] for l in open(out + '/libOSMesa.8.syms') if len(l.split()) == 2))
table('eagl', int(at[1], 16), nm(out + '/libtvpi-gl.dylib'))
table('kernel', 0, nm('src/xnu-on-pi/xnu/BUILD/obj/DEVELOPMENT_ARM64_BCM2711/kernel.development.bcm2711'))
def name(va):
    for lib, base, addrs, names in tables:
        i = bisect.bisect_right(addrs, va - base) - 1
        if i >= 0 and va - base < addrs[-1] + 65536 and (lib != 'kernel' or va >> 63):
            return lib, names[i]
    return ('kernel', hex(va)) if va >> 63 else ('system', 'cache %#x' % (va >> 12 << 12) if va < 0x300000000 else '?')
slots = {}
for l in open('userland/eagl/eagl_slots.txt'):
    m = re.match(r'\s*(0x[0-9a-f]+)\s+\S\s+(\S+)', l)
    if m: slots[int(m[1], 16)] = m[2]
def cycles(insns, l1i, l1d, l2, tlb): return insns + 13 * (l1i + l1d - l2) + 200 * l2 + 30 * tlb
rows, funcs, libs = [], {k: collections.defaultdict(lambda: [0] * 6) for k in ('draw', 'other')}, {k: collections.Counter() for k in ('draw', 'other')}
for l in open(out + '/glcost.txt'):
    p = l.split()
    if p[0] == '#': print(l.strip())
    elif p[0] == 'slot':
        n, (u, k, i, d, l2, t) = int(p[2]), map(int, p[3:9])
        rows.append((cycles(u + k, i, d, l2, t), n, u, k, i, d, l2, t, int(p[10]), int(p[11]), slots.get(int(p[1], 16), p[1])))
    elif p[0] == 'block':
        lib, f = name(int(p[2], 16)); v = list(map(int, p[3:]))
        for j in range(6): funcs[p[1]][lib, f][j] += v[j]
        libs[p[1]][lib] += cycles(*v[1:])
total = sum(r[0] for r in rows)
print('\n%-28s %7s %6s | each: %8s %7s %6s %6s %6s %5s | %8s = %5s | median insns' % ('call', 'calls', 'share', 'user', 'kernel', 'L1I', 'L1D', 'L2', 'TLB', 'cycles', 'us'))
for c, n, u, k, i, d, l2, t, mu, mk, s in sorted(rows, reverse=True)[:24]:
    print('%-28s %7d %5.1f%% |       %8d %7d %6d %6d %6d %5d | %8d = %5.1f | %d + %d' % (s, n, 100 * c / total, u / n, k / n, i / n, d / n, l2 / n, t / n, c / n, c / n / 1500, mu, mk))
print('\nupkeep of the caches and TLBs, by place: times, of them inside GL calls')
KIND = {}
def upkeep(w):
    op1, crn, crm, op2 = w >> 16 & 7, w >> 12 & 15, w >> 8 & 15, w >> 5 & 7
    if crn == 8: return 'tlbi op1=%d crm=%d op2=%d' % (op1, crm, op2)
    return {(0, 1, 0): 'ic ialluis', (0, 5, 0): 'ic iallu', (3, 5, 1): 'ic ivau', (0, 6, 1): 'dc ivac', (0, 6, 2): 'dc isw', (0, 10, 2): 'dc csw',
            (0, 14, 2): 'dc cisw', (3, 4, 1): 'dc zva', (3, 10, 1): 'dc cvac', (3, 11, 1): 'dc cvau', (3, 14, 1): 'dc civac'}.get((op1, crm, op2), 'at/other %#x' % w)
places = collections.defaultdict(lambda: [0, 0])
for l in open(out + '/glcost.txt'):
    if l.startswith('upkeep'):
        _, w, va, a, b = l.split(); w = int(w, 16)
        if upkeep(w)[:2] == 'at': continue
        k = upkeep(w), '%s %s' % name(int(va, 16)); places[k][0] += int(a); places[k][1] += int(b)
for (w, f), (a, b) in sorted(places.items(), key=lambda x: -x[1][0])[:24]: print('  %10d %8d  %-26s %s' % (a, b, w, f))
draws = next((r[1] for r in rows if r[-1] == 'glDrawElements'), 1)
for kind, per in (('draw', draws), ('other', draws)):
    print('\nin %s, by function, for each glDrawElements:' % ('glDrawElements' if kind == 'draw' else 'the other calls'), ', '.join('%s %d' % (a, b / per) for a, b in libs[kind].most_common()), 'cycles')
    for (lib, f), v in sorted(funcs[kind].items(), key=lambda x: -cycles(*x[1][1:]))[:most]:
        print('  %7d cycles  %7.1f insns %6.2f L1I %6.2f L1D %6.2f L2 %5.2f TLB  %-7s %s' % ((cycles(*v[1:]) / per,) + tuple(x / per for x in v[1:]) + (lib, f)))
