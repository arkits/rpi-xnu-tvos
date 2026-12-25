#!/usr/bin/env python3
"""Writes the kernel's osfmk/arm64/bcm2711_crypto_tables.h, and with a directory holding tvOS's libcorecrypto.dylib and
libz.1.dylib (ipsw dyld extract) prints ce_loops[] for bcm2711_crypto_fast.h. The addresses below are tvOS 26.4's (23L243):
for another one, look the five loops up in a disassembly first.
usage: tables.py [DIRECTORY]"""
import os, re, struct, sys
K = os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../src/xnu-on-pi/xnu/osfmk/arm64/')
sb=re.search(r'ce_sbox\[256\] = \{(.*?)\};',open(K+'bcm2711_crypto_emu.h').read(),re.S)[1]
S=[int(x,16) for x in re.findall(r'0x[0-9a-f]+',sb)]; assert len(S)==256
I=[0]*256
for i,x in enumerate(S): I[x]=i
def x2(a): return ((a<<1)^(0x1b if a&0x80 else 0))&0xff
def mul(a,b):
    r=0
    while b:
        if b&1: r^=a
        a=x2(a); b>>=1
    return r
Te=[mul(s,2)|s<<8|s<<16|mul(s,3)<<24 for s in S]
Td=[mul(s,14)|mul(s,9)<<8|mul(s,13)<<16|mul(s,11)<<24 for s in I]
def tab(name,t,ty,w,per,c):
    o='/* %s */\nstatic const %s %s[%d] = {\n'%(c,ty,name,len(t))
    for i in range(0,len(t),per): o+='\t'+', '.join('0x%0*x'%(w,v) for v in t[i:i+per])+',\n'
    return o+'};\n\n'
# x^-8 * n: what the low byte becomes, in the top 16 bits
R=[]
for n in range(256):
    z=n
    for _ in range(8): z=(z>>1)^((0xE1<<120) if z&1 else 0)
    R.append(z>>112); assert z==(z>>112)<<112
def primes(n):
    p=[];k=2
    while len(p)<n:
        if all(k%q for q in p): p.append(k)
        k+=1
    return p
def cbrt_frac(p):
    # floor(frac(p^(1/3))*2^32)
    n=p<<96; lo,hi=0,1<<40
    while lo<hi:
        m=(lo+hi+1)//2
        if m**3<=n: lo=m
        else: hi=m-1
    return lo&0xffffffff
KK=[cbrt_frac(p) for p in primes(64)]; assert KK[0]==0x428a2f98 and KK[63]==0xc67178f2
o='''/*
 * Tables for bcm2711_crypto_emu.h and bcm2711_crypto_fast.h, worked out from the definitions in FIPS 197, FIPS 180-4
 * and SP 800-38D by rpi-xnu's tools/cryptoemu-test/tables.py.
 */
#ifndef BCM2711_CRYPTO_TABLES_H
#define BCM2711_CRYPTO_TABLES_H

#include <stdint.h>

'''
o+=tab('ce_inv_sbox_table',I,'uint8_t',2,16,"AES's inverse S-box")
o+=tab('ce_te',Te,'uint32_t',8,8,"SubBytes and MixColumns of a byte in row 0; for row n, turned left by 8n bits")
o+=tab('ce_td',Td,'uint32_t',8,8,"InvSubBytes and InvMixColumns of a byte in row 0; for row n, turned left by 8n bits")
o+=tab('ce_ghash_r',R,'uint16_t',4,12,"GHASH, bits in their natural order: what the 8 lowest bits become, divided by x^8, in the 16 highest")
o+=tab('ce_k256',KK,'uint32_t',8,8,"SHA256's constants")
open(K+'bcm2711_crypto_tables.h','w').write(o.rstrip()+'\n\n#endif /* BCM2711_CRYPTO_TABLES_H */\n')
if len(sys.argv) < 2:
    sys.exit()
D=sys.argv[1]+'/'
cc=open(D+'libcorecrypto.dylib','rb').read(); z=open(D+'libz.1.dylib','rb').read()
def loop(d,base,a,b,n):
    w=struct.unpack('<%dI'%((b-a)//4),d[a-base:b-base]); h=0xcbf29ce484222325
    for x in w: h=((h^x)*0x100000001b3)&(2**64-1)
    print('\t{ 0x%08x, %3d, %-14s 0x%016xull },'%(w[0],len(w),n+',',h))
B=0x223df7000
loop(cc,B,0x223df87c0,0x223df8e28,'CE_GCM_ENCRYPT')
loop(cc,B,0x223df9280,0x223df98cc,'CE_GCM_DECRYPT')
loop(cc,B,0x223dfca10,0x223dfcbfc,'CE_SHA1')
loop(cc,B,0x223dfddf4,0x223dfdfd0,'CE_SHA256')
loop(z,0x223a01000,0x223a06728,0x223a06788,'CE_CRC32')
