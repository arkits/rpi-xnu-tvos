/* Check osfmk/arm64/bcm2711_crypto_emu.h against a CPU that has the Cryptography Extension (Apple silicon).
 * build+run: tools/cryptoemu-test/run.sh */
#include <arm_neon.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../src/xnu-on-pi/xnu/osfmk/arm64/bcm2711_crypto_emu.h"

static ce_vec_t rnd(void) { ce_vec_t v; for (int i = 0; i < 16; i++) v.b[i] = (uint8_t)arc4random(); return v; }
#define U8(v) vld1q_u8((v).b)
#define U32(v) vld1q_u32((v).w)
static int fails;
static void check(const char *name, uint32_t instr, ce_vec_t a, ce_vec_t b, ce_vec_t c, ce_vec_t want) {
	ce_vec_t v[32]; memset(v, 0, sizeof v); v[0] = a; v[1] = b; v[2] = c;
	if (!bcm2711_crypto_emulate(instr, v)) { printf("%s: not decoded (%08x)\n", name, instr); fails++; return; }
	if (memcmp(&v[0], &want, 16)) { if (fails++ < 10) printf("%s: mismatch\n", name); }
}
int main(void) {
	const unsigned rd = 0, rn = 1, rm = 2;
	for (int it = 0; it < 20000; it++) {
		ce_vec_t a = rnd(), b = rnd(), c = rnd(), w;
		vst1q_u8(w.b, vaeseq_u8(U8(a), U8(b)));  check("aese", 0x4e284800 | rn << 5 | rd, a, b, c, w);
		vst1q_u8(w.b, vaesdq_u8(U8(a), U8(b)));  check("aesd", 0x4e285800 | rn << 5 | rd, a, b, c, w);
		vst1q_u8(w.b, vaesmcq_u8(U8(b)));        check("aesmc", 0x4e286800 | rn << 5 | rd, a, b, c, w);
		vst1q_u8(w.b, vaesimcq_u8(U8(b)));       check("aesimc", 0x4e287800 | rn << 5 | rd, a, b, c, w);
		vst1q_u32(w.w, vsha1cq_u32(U32(a), b.w[0], U32(c))); check("sha1c", 0x5e000000 | rm << 16 | 0 << 12 | rn << 5 | rd, a, b, c, w);
		vst1q_u32(w.w, vsha1pq_u32(U32(a), b.w[0], U32(c))); check("sha1p", 0x5e000000 | rm << 16 | 1 << 12 | rn << 5 | rd, a, b, c, w);
		vst1q_u32(w.w, vsha1mq_u32(U32(a), b.w[0], U32(c))); check("sha1m", 0x5e000000 | rm << 16 | 2 << 12 | rn << 5 | rd, a, b, c, w);
		vst1q_u32(w.w, vsha1su0q_u32(U32(a), U32(b), U32(c))); check("sha1su0", 0x5e000000 | rm << 16 | 3 << 12 | rn << 5 | rd, a, b, c, w);
		vst1q_u32(w.w, vsha256hq_u32(U32(a), U32(b), U32(c))); check("sha256h", 0x5e000000 | rm << 16 | 4 << 12 | rn << 5 | rd, a, b, c, w);
		vst1q_u32(w.w, vsha256h2q_u32(U32(a), U32(b), U32(c))); check("sha256h2", 0x5e000000 | rm << 16 | 5 << 12 | rn << 5 | rd, a, b, c, w);
		vst1q_u32(w.w, vsha256su1q_u32(U32(a), U32(b), U32(c))); check("sha256su1", 0x5e000000 | rm << 16 | 6 << 12 | rn << 5 | rd, a, b, c, w);
		memset(&w, 0, 16); w.w[0] = vsha1h_u32(b.w[0]); check("sha1h", 0x5e280800 | 0 << 12 | rn << 5 | rd, a, b, c, w);
		vst1q_u32(w.w, vsha1su1q_u32(U32(a), U32(b))); check("sha1su1", 0x5e280800 | 1 << 12 | rn << 5 | rd, a, b, c, w);
		vst1q_u32(w.w, vsha256su0q_u32(U32(a), U32(b))); check("sha256su0", 0x5e280800 | 2 << 12 | rn << 5 | rd, a, b, c, w);
		poly128_t p = vmull_p64(b.d[0], c.d[0]); memcpy(w.b, &p, 16); check("pmull", 0x0ee0e000 | rm << 16 | rn << 5 | rd, a, b, c, w);
		p = vmull_high_p64(vld1q_p64((poly64_t *)b.d), vld1q_p64((poly64_t *)c.d)); memcpy(w.b, &p, 16);
		check("pmull2", 0x4ee0e000 | rm << 16 | rn << 5 | rd, a, b, c, w);
	}
	/* things that must not be taken: 8-bit PMULL (base Advanced SIMD), an ordinary add */
	ce_vec_t v[32] = {0};
	if (bcm2711_crypto_emulate(0x0e22e020, v) || bcm2711_crypto_emulate(0x8b020020, v)) { printf("decoded a non-crypto instruction\n"); fails++; }
	printf(fails ? "FAIL (%d)\n" : "PASS: 16 instructions x 20000 random inputs match the CPU\n", fails);
	return fails != 0;
}
