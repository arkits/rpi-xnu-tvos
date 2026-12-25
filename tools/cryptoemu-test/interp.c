/*
 * Check the kernel's A64 interpreter (ce_step/ce_run in osfmk/arm64/bcm2711_crypto_emu.h) against this Mac's CPU.
 *
 * 1. Random instructions of every form it takes: each runs in the interpreter and then on the CPU (in stub.s,
 *    copied into a JIT page) from the same registers, flags, vector registers and memory; all of them must match
 *    after. Cases that would use SP, or touch memory outside the test buffer, are left to part 2.
 * 2. Whole functions of tvOS 26.4's libcorecrypto and libz (the ones the Pi's crypto traps were in), their
 *    __TEXT copied into a JIT page: each is called on the CPU and run in the interpreter from its first
 *    instruction to its RET, on the same random inputs; outputs must match.
 * build+run: tools/cryptoemu-test/run.sh
 */
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "../../src/xnu-on-pi/xnu/osfmk/arm64/bcm2711_crypto_emu.h"

struct state {
	uint64_t x[31];
	uint64_t nzcv;
	ce_vec_t v[32];
};
extern char stub_start[], stub_slot[], stub_end[];

#define MEM (64 * 1024)
static uint8_t *mem, *shadow;           /* the CPU's memory and the interpreter's copy */
static int fails, checked, oob;

static uint64_t
rnd64(void)
{
	return (uint64_t)arc4random() << 32 | arc4random();
}

/* the interpreter's memory in part 1: the shadow of mem, nothing else */
static int
shadow_load(uint64_t a, void *to, size_t n)
{
	uint64_t base = (uint64_t)mem;
	if (a < base || a - base > MEM - n) {          /* (a + n may wrap) */
		oob = 1;
		return -1;
	}
	memcpy(to, shadow + (a - base), n);
	return 0;
}

static int
shadow_store(uint64_t a, const void *from, size_t n)
{
	uint64_t base = (uint64_t)mem;
	if (a < base || a - base > MEM - n) {          /* (a + n may wrap) */
		oob = 1;
		return -1;
	}
	memcpy(shadow + (a - base), from, n);
	return 0;
}

/* part 2: real memory */
/* data of which a part is not there (part 2) */
static uint64_t gone_from, gone_to;

static int
plain_load(uint64_t a, void *to, size_t n)
{
	if (a + n > gone_from && a < gone_to) {
		return 1;
	}
	memcpy(to, (void *)a, n);
	return 0;
}

static int
plain_store(uint64_t a, const void *from, size_t n)
{
	if (a + n > gone_from && a < gone_to) {
		return 1;
	}
	memcpy((void *)a, from, n);
	return 0;
}

static sigjmp_buf trap;
static volatile int trapped;

static void
on_signal(int sig)
{
	trapped = sig;
	siglongjmp(trap, 1);
}

struct form {
	const char *name;
	uint32_t mask, value;
	int branch;                     /* 1: B (imm26), 2: imm19 at 23:5, 3: imm14 at 18:5 */
	int tested, taken;
};

static struct form forms[] = {
	{ "add/sub imm", 0x1f800000, 0x11000000 },
	{ "logical imm", 0x1f800000, 0x12000000 },
	{ "move wide", 0x1f800000, 0x12800000 },
	{ "bitfield", 0x1f800000, 0x13000000 },
	{ "extr", 0x7fa00000, 0x13800000 },
	{ "adr/adrp", 0x1f000000, 0x10000000 },
	{ "add/sub shifted", 0x1f200000, 0x0b000000 },
	{ "logical shifted", 0x1f000000, 0x0a000000 },
	{ "ldr/str unsigned", 0x3b000000, 0x39000000 },
	{ "ldr/str imm9", 0x3b200000, 0x38000000 },
	{ "ldr/str register", 0x3b200c00, 0x38200800 },
	{ "ldp/stp", 0x3a000000, 0x28000000 },
	{ "ld1/st1", 0xbfbf0000, 0x0c000000 },
	{ "ld1/st1 post", 0xbfa00000, 0x0c800000 },
	{ "vector logical", 0x9f20fc00, 0x0e201c00 },
	{ "vector add/sub", 0x9f20fc00, 0x0e208400 },
	{ "movi/mvni/orr/bic", 0x9ff80400, 0x0f000400 },
	{ "sshr/ushr", 0x9f80fc00, 0x0f000400 },
	{ "shl", 0xbf80fc00, 0x0f005400 },
	{ "ext", 0xbfe08400, 0x2e000000 },
	{ "tbl/tbx", 0xbfe08c00, 0x0e000000 },
	{ "rev64/rev32", 0x9f3efc00, 0x0e200800 },
	{ "rev16", 0x9f3efc00, 0x0e201800 },
	{ "dup element", 0xbfe0fc00, 0x0e000400 },
	{ "dup general", 0xbfe0fc00, 0x0e000c00 },
	{ "ins general", 0xffe0fc00, 0x4e001c00 },
	{ "umov", 0xbfe0fc00, 0x0e003c00 },
	{ "ins element", 0xffe08400, 0x6e000400 },
	{ "fmov x,d", 0xfffffc00, 0x9e660000 },
	{ "fmov d,x", 0xfffffc00, 0x9e670000 },
	{ "fmov w,s", 0xfffffc00, 0x1e260000 },
	{ "fmov s,w", 0xfffffc00, 0x1e270000 },
	{ "fmov x,v.d[1]", 0xfffffc00, 0x9eae0000 },
	{ "fmov v.d[1],x", 0xfffffc00, 0x9eaf0000 },
	{ "aes", 0xffffcc00, 0x4e284800 },
	{ "sha 3-reg", 0xffe08c00, 0x5e000000 },
	{ "sha 2-reg", 0xffffcc00, 0x5e280800 },
	{ "pmull", 0xbfe0fc00, 0x0ee0e000 },
	{ "b", 0xfc000000, 0x14000000, 1 },
	{ "b.cond", 0xff000010, 0x54000000, 2 },
	{ "cbz/cbnz", 0x7e000000, 0x34000000, 2 },
	{ "tbz/tbnz", 0x7e000000, 0x36000000, 3 },
};

static uint64_t
rnd_value(void)
{
	switch (arc4random_uniform(6)) {
	case 0: return arc4random_uniform(64);
	case 1: return (uint64_t)mem + MEM / 2 + arc4random_uniform(1024) - 512;
	case 2: return (uint64_t)mem + MEM / 2 + arc4random_uniform(64) * 16 - 512;
	case 3: return (uint32_t)rnd64();
	case 4: return 0xffffffffffffff00ull | arc4random_uniform(256);
	default: return rnd64();
	}
}

static void
part1(void *jit, int per_form)
{
	size_t len = (size_t)(stub_end - stub_start), slot = (size_t)(stub_slot - stub_start);
	void (*run)(struct state *) = (void (*)(struct state *))jit;
	uint64_t slot_pc = (uint64_t)jit + slot;

	for (unsigned f = 0; f < sizeof(forms) / sizeof(forms[0]); f++) {
		struct form *F = &forms[f];
		for (int tries = 0; F->tested < per_form && tries < per_form * 400; tries++) {
			uint32_t i = F->value | (arc4random() & ~F->mask);
			if (F->branch == 1) {
				i = (i & ~0x3ffffffu) | (1 + arc4random_uniform(2));
			} else if (F->branch == 2) {
				i = (i & ~(0x7ffffu << 5)) | (1 + arc4random_uniform(2)) << 5;
			} else if (F->branch == 3) {
				i = (i & ~(0x3fffu << 5)) | (1 + arc4random_uniform(2)) << 5;
			}
			unsigned regs[4] = { i & 31, (i >> 5) & 31, (i >> 16) & 31, (i >> 10) & 31 };
			int bad = 0;
			for (int k = 0; k < 4; k++) {
				bad |= regs[k] == 16 || regs[k] == 18;
			}
			if (bad && !F->branch) {
				continue;
			}
			if (F->branch && (regs[0] == 16 || regs[0] == 18)) {
				continue;
			}

			struct state s, cpu;
			for (int k = 0; k < 31; k++) {
				s.x[k] = rnd_value();
			}
			s.x[18] = 0;
			s.nzcv = (uint64_t)arc4random_uniform(16) << 28;
			for (int k = 0; k < 32; k++) {
				s.v[k].d[0] = rnd64();
				s.v[k].d[1] = rnd64();
			}
			arc4random_buf(mem, MEM);
			memcpy(shadow, mem, MEM);

			/* the interpreter: the instruction, then (unless it branched past it) slot 1's MOVZ */
			ce_vec_t iv[32];
			memcpy(iv, s.v, sizeof iv);
			ce_cpu_t c = { .pc = slot_pc, .nzcv = (uint32_t)s.nzcv, .v = iv };
			memcpy(c.x, s.x, sizeof s.x);
			c.x[31] = 0x5a5a5a5a5a5a5a50ull;
			oob = 0;
			if (!ce_step(&c, i, shadow_load, shadow_store)) {
				continue;                       /* not taken, or memory outside the buffer */
			}
			if (c.used_sp || oob) {
				continue;
			}
			if (c.pc == slot_pc + 4) {
				c.x[16] = 0xaaaa;
				c.pc += 4;
			} else if (c.pc != slot_pc + 8) {
				printf("%s %08x: went to %+lld\n", F->name, i, (long long)(c.pc - slot_pc));
				fails++;
				continue;
			}

			/* the CPU */
			pthread_jit_write_protect_np(0);
			memcpy((char *)jit + slot, &i, 4);
			pthread_jit_write_protect_np(1);
			sys_icache_invalidate((char *)jit + slot, 4);
			cpu = s;
			trapped = 0;
			if (sigsetjmp(trap, 1) == 0) {
				run(&cpu);
			}
			if (trapped) {
				if (fails++ < 30) {
					printf("%s %08x: the interpreter ran it, the CPU took signal %d (x%u=%llx x%u=%llx mem %p)\n", F->name, i, trapped,
					    regs[1], (unsigned long long)s.x[regs[1]], regs[2], (unsigned long long)s.x[regs[2]], mem);
				}
				continue;
			}
			(void)len;
			F->tested++;
			checked++;
			if ((c.pc == slot_pc + 8) && F->branch) {
				F->taken++;
			}
			int diff = 0;
			for (int k = 0; k < 31; k++) {
				if (k != 18 && c.x[k] != cpu.x[k]) {
					if (fails < 30) {
						printf("%s %08x: x%d interpreter %016llx CPU %016llx\n", F->name, i, k,
						    (unsigned long long)c.x[k], (unsigned long long)cpu.x[k]);
					}
					diff = 1;
				}
			}
			if ((c.nzcv & 0xf0000000) != (cpu.nzcv & 0xf0000000)) {
				if (fails < 30) {
					printf("%s %08x: nzcv interpreter %x CPU %llx\n", F->name, i, c.nzcv, (unsigned long long)cpu.nzcv);
				}
				diff = 1;
			}
			for (int k = 0; k < 32; k++) {
				if (memcmp(&iv[k], &cpu.v[k], 16) != 0) {
					if (fails < 30) {
						printf("%s %08x: v%d interpreter %016llx%016llx CPU %016llx%016llx\n", F->name, i, k,
						    (unsigned long long)iv[k].d[1], (unsigned long long)iv[k].d[0],
						    (unsigned long long)cpu.v[k].d[1], (unsigned long long)cpu.v[k].d[0]);
					}
					diff = 1;
				}
			}
			if (memcmp(mem, shadow, MEM) != 0) {
				if (fails < 30) {
					printf("%s %08x: memory differs\n", F->name, i);
				}
				diff = 1;
			}
			fails += diff;
		}
		if (F->tested < per_form) {
			printf("%s: only %d cases\n", F->name, F->tested);
			fails++;
		}
	}
}

/* ---- part 2 ---- */

static uint8_t *
map_text(const char *path, uint64_t vmaddr, size_t size, void **jit_out)
{
	FILE *f = fopen(path, "rb");
	if (f == NULL) {
		perror(path);
		exit(2);
	}
	uint8_t *buf = malloc(size);
	size_t got = fread(buf, 1, size, f);
	fclose(f);
	if (got != size) {
		fprintf(stderr, "%s: short\n", path);
		exit(2);
	}
	void *jit = mmap(NULL, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
	pthread_jit_write_protect_np(0);
	memcpy(jit, buf, size);
	pthread_jit_write_protect_np(1);
	sys_icache_invalidate(jit, size);
	free(buf);
	*jit_out = jit;
	(void)vmaddr;
	return jit;
}

/* run fn(a[0..5]) in the interpreter from its first instruction; it must stop at a RET. PLAIN: every instruction by
 * itself, without bcm2711_crypto_fast.h */
struct end {
	ce_cpu_t c;
	ce_vec_t v[32];
	unsigned count;
	int ok;
};

static void
finish(struct end *e)
{
	unsigned n;
	do {                                    /* (it comes back after 64 KB of data) */
		n = ce_run(&e->c, 50 * 1000 * 1000, plain_load, plain_store);
		e->count += n;
	} while (n != 0 && *(uint32_t *)e->c.pc != 0xd65f03c0);
	e->ok = *(uint32_t *)e->c.pc == 0xd65f03c0;
}

static void
interpret(uint64_t fn, const uint64_t a[6], int plain, struct end *e)
{
	static uint8_t stack[64 * 1024];
	memset(e, 0, sizeof *e);
	e->c = (ce_cpu_t){ .pc = fn, .v = e->v, .plain = plain };
	memcpy(e->c.x, a, 6 * sizeof a[0]);
	e->c.x[31] = (uint64_t)(stack + sizeof stack);
	finish(e);
	if (!e->ok && gone_to == 0) {
		printf("  stopped at +%#llx on %08x, not RET\n", (unsigned long long)(e->c.pc - fn), *(uint32_t *)e->c.pc);
	}
}

static int
compare(const char *what, const void *a, const void *b, size_t n)
{
	if (memcmp(a, b, n) == 0) {
		return 0;
	}
	printf("%s: interpreter and CPU differ\n", what);
	fails++;
	return 1;
}

static void
part2(const char *dir, int rounds)
{
	char path[1024];
	void *jcc, *jz;
	const uint64_t cc_text = 0x223df7000, z_text = 0x223a01000;
	snprintf(path, sizeof path, "%s/libcorecrypto.dylib", dir);
	uint8_t *cc = map_text(path, cc_text, 0xac000, &jcc);
	snprintf(path, sizeof path, "%s/libz.1.dylib", dir);
	uint8_t *z = map_text(path, z_text, 0x10000, &jz);
#define AT(base, text, addr) ((uint64_t)(base) + ((addr) - (text)))
	enum { ECB, SHA, CRC, GCM };
	struct {
		const char *name;
		uint64_t fn;
		int kind;
	} fns[] = {
		{ "AccelerateCrypto_ecb_AES_encrypt", AT(cc, cc_text, 0x223df7fd0), ECB },
		{ "AccelerateCrypto_ecb_AES_decrypt", AT(cc, cc_text, 0x223e2a8f0), ECB },
		{ "AccelerateCrypto_SHA1_compress", AT(cc, cc_text, 0x223dfc840), SHA },
		{ "AccelerateCrypto_SHA256_compress", AT(cc, cc_text, 0x223dfdd10), SHA },
		{ "gcmEncrypt", AT(cc, cc_text, 0x223df8300), GCM },
		{ "gcmDecrypt", AT(cc, cc_text, 0x223df9250), GCM },
		{ "libz crc32 (PMULL fold)", AT(z, z_text, 0x223a066f0), CRC },
	};
	enum { MOST = 200 * 1024, STATE = 0x200 };
	static uint8_t data[MOST + 64], buf[3][MOST + 64], state[3][STATE + 16];
	static uint8_t key[256] __attribute__((aligned(16))), htable[512] __attribute__((aligned(16)));
	for (unsigned f = 0; f < sizeof(fns) / sizeof(fns[0]); f++) {
		unsigned long long count = 0, bytes = 0;
		int bad = 0;
		for (int r = 0; r < rounds && !bad; r++) {
			/* mostly a few blocks, sometimes many: more than one go of the interpreter does */
			const unsigned most = r % 50 == 49 ? MOST / 64 : r % 4 == 3 ? 200 : 9, off = arc4random_uniform(33);
			unsigned len = 64 * arc4random_uniform(most), in_place = arc4random_uniform(2);
			struct end e[3];
			uint64_t ret_cpu = 0;
			memset(buf, 0, sizeof buf);
			arc4random_buf(data, len + 64 + off);
			arc4random_buf(state[0], sizeof state[0]);
			arc4random_buf(key, sizeof key);
			*(uint32_t *)(key + 0xf0) = 16 * (uint32_t[]){ 10, 12, 14 }[arc4random_uniform(3)];
			if (fns[f].kind != SHA) {
				len += 16 * (1 + arc4random_uniform(4));
			}
			if (fns[f].kind == GCM) {       /* (now and then a counter that is about to wrap) */
				len += arc4random_uniform(16) / 15 * 8;
				len &= ~15u;
				if (r % 5 == 0) {
					memset(state[0] + 0x2c, 0xff, 3);
				}
				uint8_t h[16];
				arc4random_buf(h, sizeof h);
				((void (*)(void *, void *))AT(cc, cc_text, 0x223df9f80))(htable, h);
			}
			memcpy(state[1], state[0], sizeof state[0]);
			memcpy(state[2], state[0], sizeof state[0]);
			for (int w = 0; w < 3; w++) {           /* the CPU; the interpreter; the same without the fast loops */
				uint8_t *out = buf[w] + off;
				if (in_place) {
					memcpy(out, data + off, len);
				} else {
					memset(out, 0, len + 16);
				}
				uint8_t *in = in_place ? out : data + off;
				uint64_t a[6] = { 0 };
				switch (fns[f].kind) {
				case ECB: a[0] = (uint64_t)key; a[1] = len / 16; a[2] = (uint64_t)in; a[3] = (uint64_t)out; break;
				case SHA: a[0] = (uint64_t)state[w]; a[1] = len / 64; a[2] = (uint64_t)data + off; break;
				case CRC: a[0] = *(uint32_t *)state[w]; a[1] = (uint64_t)data + off; a[2] = len; break;
				case GCM:
					a[0] = (uint64_t)in; a[1] = (uint64_t)out; a[2] = (uint64_t)state[w]; a[3] = len;
					a[4] = (uint64_t)htable; a[5] = (uint64_t)key;
					break;
				}
				if (w == 0) {
					ret_cpu = ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))fns[f].fn)(
					    a[0], a[1], a[2], a[3], a[4], a[5]);
				} else {
					interpret(fns[f].fn, a, w == 2, &e[w]);
				}
			}
			bad = !e[1].ok || !e[2].ok;
			for (int w = 1; w < 3 && !bad; w++) {
				const char *what = fns[f].name;
				bad = (fns[f].kind != CRC && compare(what, buf[0], buf[w], sizeof buf[0])) ||
				    compare(what, state[0], state[w], sizeof state[0]) ||
				    (fns[f].kind == CRC && (uint32_t)ret_cpu != (uint32_t)e[w].c.x[0]);
			}
			/* and every register as without the fast loops, but for those that say where the data is */
			for (int k = 0; k < 32 && !bad && fns[f].kind != CRC; k++) {
				const uint64_t x = e[1].c.x[k], y = e[2].c.x[k];
				bad = x != y && x - (uint64_t)buf[1] != y - (uint64_t)buf[2] && x - (uint64_t)state[1] != y - (uint64_t)state[2];
				if (bad || memcmp(&e[1].v[k], &e[2].v[k], 16) != 0) {
					printf("%s: register %d is not what it is without the fast loops\n", fns[f].name, k);
					bad = 1;
				}
			}
			if (!bad && (e[1].c.nzcv != e[2].c.nzcv)) {
				printf("%s: flags\n", fns[f].name);
				bad = 1;
			}
			if (bad) {
				printf("%s: wrong with %u bytes\n", fns[f].name, len);
				fails++;
			}
			count += e[2].count;
			bytes += len;
			if (bad || fns[f].kind == CRC || len < 256) {
				continue;
			}
			/* a page that is not there, somewhere in the data: the thread must be left at the same instruction with the fast
			 * loops as without, and end with the same registers and memory when the page has come */
			uint64_t pc[3];
			unsigned stopped = 0;
			const unsigned gone = arc4random_uniform(len), of_out = arc4random_uniform(2) && fns[f].kind != SHA;
			for (int w = 1; w < 3; w++) {
				uint8_t *out = buf[w] + off, *in = in_place ? out : data + off;
				memcpy(state[w], state[0], sizeof state[0]);
				in_place ? memcpy(out, data + off, len) : memset(out, 0, len);
				uint64_t a[6] = { (uint64_t)in, (uint64_t)out, (uint64_t)state[w], len, (uint64_t)htable, (uint64_t)key };
				if (fns[f].kind == SHA) {
					a[0] = (uint64_t)state[w]; a[1] = len / 64; a[2] = (uint64_t)(in = data + off);
				} else if (fns[f].kind == ECB) {
					a[0] = (uint64_t)key; a[1] = len / 16; a[2] = (uint64_t)in; a[3] = (uint64_t)out;
				}
				gone_from = (uint64_t)(of_out ? out : in) + gone;
				gone_to = (uint64_t)(of_out ? out : in) + len;
				interpret(fns[f].fn, a, w == 2, &e[w]);
				gone_from = gone_to = 0;
				stopped += !e[w].ok;
				pc[w] = e[w].c.pc;
				finish(&e[w]);          /* (the page has come; the thread goes on) */
			}
			for (int k = 0; k < 32 && !bad; k++) {
				const uint64_t x = e[1].c.x[k], y = e[2].c.x[k];
				bad = (x != y && x - (uint64_t)buf[1] != y - (uint64_t)buf[2] && x - (uint64_t)state[1] != y - (uint64_t)state[2]) ||
				    memcmp(&e[1].v[k], &e[2].v[k], 16) != 0;
			}
			if (bad || pc[1] != pc[2] || stopped != 2 || !e[1].ok || !e[2].ok || memcmp(buf[1], buf[2], sizeof buf[1]) != 0 ||
			    memcmp(state[1], state[2], sizeof state[1]) != 0) {
				printf("%s: a fault at byte %u of %u: not left as without the fast loops\n", fns[f].name, gone, len);
				bad = 1;
				fails++;
			}
		}
		printf("%-33s %s, %d calls, %llu KB, %llu instructions to the RET\n", fns[f].name, bad ? "FAIL" : "same", rounds,
		    bytes >> 10, count);
	}
}

/* part 4 (CRYPTOEMU_BENCH set): how fast the interpreter is on tvOS's functions, on this Mac */
#include <mach/mach_time.h>
static double
now_ns(void)
{
	static mach_timebase_info_data_t tb;
	if (tb.denom == 0) {
		mach_timebase_info(&tb);
	}
	return (double)mach_absolute_time() * tb.numer / tb.denom;
}

static void
part4(const char *dir)
{
	char path[1024];
	void *jcc, *jz;
	snprintf(path, sizeof path, "%s/libcorecrypto.dylib", dir);
	uint8_t *cc = map_text(path, 0x223df7000, 0xac000, &jcc);
	snprintf(path, sizeof path, "%s/libz.1.dylib", dir);
	uint8_t *z = map_text(path, 0x223a01000, 0x10000, &jz);
	static uint8_t in[65536], out[65536], key[256], st[512], htable[512];
	arc4random_buf(in, sizeof in);
	arc4random_buf(key, sizeof key);
	*(uint32_t *)(key + 0xf0) = 160;
	arc4random_buf(st, sizeof st);
	((void (*)(void *, void *))((uint64_t)cc + (0x223df9f80 - 0x223df7000)))(htable, st);
	struct { const char *name; uint64_t fn; uint64_t a[6]; size_t bytes; } b[] = {
		{ "AES-128 ECB, 1 block at a time", (uint64_t)cc + (0x223df7fd0 - 0x223df7000), { (uint64_t)key, 1, (uint64_t)in, (uint64_t)out }, 16 },
		{ "AES-128 ECB, 64 blocks", (uint64_t)cc + (0x223df7fd0 - 0x223df7000), { (uint64_t)key, 64, (uint64_t)in, (uint64_t)out }, 1024 },
		{ "SHA256, 64 blocks", (uint64_t)cc + (0x223dfdd10 - 0x223df7000), { (uint64_t)st, 64, (uint64_t)in, 0 }, 4096 },
		{ "SHA1, 64 blocks", (uint64_t)cc + (0x223dfc840 - 0x223df7000), { (uint64_t)st, 64, (uint64_t)in, 0 }, 4096 },
		{ "CRC32 fold, 4 KiB", (uint64_t)z + (0x223a066f0 - 0x223a01000), { 0x12345678, (uint64_t)in, 4096, 0 }, 4096 },
		{ "AES-128 GCM decrypt, 16 KiB", (uint64_t)cc + (0x223df9250 - 0x223df7000), { (uint64_t)in, (uint64_t)out, (uint64_t)st, 16384, (uint64_t)htable, (uint64_t)key }, 16384 },
		{ "AES-128 GCM encrypt, 1 KiB", (uint64_t)cc + (0x223df8300 - 0x223df7000), { (uint64_t)in, (uint64_t)out, (uint64_t)st, 1024, (uint64_t)htable, (uint64_t)key }, 1024 },
	};
	for (unsigned k = 0; k < sizeof(b) / sizeof(b[0]); k++) {
		double per[2];
		struct end e;
		for (int plain = 0; plain < 2; plain++) {
			unsigned reps = 0;
			double t0 = now_ns(), t1;
			do {
				interpret(b[k].fn, b[k].a, plain, &e);
				reps++;
				t1 = now_ns();
			} while (t1 - t0 < 2e8);
			per[plain] = (t1 - t0) / reps;
		}
		printf("part 4: %-32s %6u instructions, %6.1f MB/s; one by one %5.1f MB/s\n", b[k].name, e.count,
		    b[k].bytes * 1e3 / per[0], b[k].bytes * 1e3 / per[1]);
	}
}

/* part 3: which instructions of the crypto functions would stop the interpreter? (decoded on a dummy state) */
static uint8_t dummy[256];
static int dummy_load(uint64_t a, void *to, size_t n) { (void)a; memset(to, 0, n); return 0; }
static int dummy_store(uint64_t a, const void *from, size_t n) { (void)a; (void)from; (void)n; return 0; }

static void
part3(const char *dir, const char *list)
{
	char path[1024];
	snprintf(path, sizeof path, "%s/%s", dir, list);
	FILE *f = fopen(path, "r");
	if (f == NULL) {
		return;
	}
	char line[256];
	int total = 0, stop = 0;
	while (fgets(line, sizeof line, f)) {             /* "address word" per line */
		unsigned long long a;
		unsigned w;
		if (sscanf(line, "%llx %x", &a, &w) != 2) {
			continue;
		}
		ce_vec_t v[32];
		memset(v, 0, sizeof v);
		ce_cpu_t c = { .pc = 0x1000, .v = v };
		c.x[31] = (uint64_t)dummy;
		total++;
		if (!ce_step(&c, w, dummy_load, dummy_store)) {
			stop++;
			printf("  stops at %llx: %08x\n", a, w);
		}
	}
	fclose(f);
	printf("part 3: %d of the %d instructions in the crypto functions stop the interpreter\n", stop, total);
}

int
main(int argc, char **argv)
{
	int per_form = argc > 2 ? atoi(argv[2]) : 3000;
	signal(SIGILL, on_signal);
	signal(SIGSEGV, on_signal);
	signal(SIGBUS, on_signal);
	mem = aligned_alloc(4096, MEM);
	shadow = malloc(MEM);
	size_t len = (size_t)(stub_end - stub_start);
	void *jit = mmap(NULL, 16384, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
	pthread_jit_write_protect_np(0);
	memcpy(jit, stub_start, len);
	pthread_jit_write_protect_np(1);
	sys_icache_invalidate(jit, len);

	part1(jit, per_form);
	int taken = 0;
	for (unsigned f = 0; f < sizeof(forms) / sizeof(forms[0]); f++) {
		taken += forms[f].branch ? forms[f].taken : 0;
	}
	printf("part 1: %d instructions of %zu forms, the same as the CPU's in every register, flag and byte "
	    "(%d branches taken)%s\n", checked, sizeof(forms) / sizeof(forms[0]), taken, fails ? " -- NOT ALL" : "");
	if (argc > 1) {
		part2(argv[1], 300);
		part3(argv[1], "crypto-words.txt");
		if (getenv("CRYPTOEMU_BENCH")) {
			part4(argv[1]);
		}
	}
	printf(fails ? "FAIL (%d)\n" : "PASS\n", fails);
	return fails != 0;
}
