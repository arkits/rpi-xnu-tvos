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
static int
plain_load(uint64_t a, void *to, size_t n)
{
	memcpy(to, (void *)a, n);
	return 0;
}

static int
plain_store(uint64_t a, const void *from, size_t n)
{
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

/* run fn(a0..a3) in the interpreter from its first instruction; it must stop at a RET */
static uint64_t
interpret(uint64_t fn, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, unsigned *count, int *ok)
{
	static uint8_t stack[64 * 1024];
	ce_vec_t v[32];
	memset(v, 0, sizeof v);
	ce_cpu_t c = { .pc = fn, .v = v };
	c.x[0] = a0; c.x[1] = a1; c.x[2] = a2; c.x[3] = a3;
	c.x[31] = (uint64_t)(stack + sizeof stack);
	*count = ce_run(&c, 50 * 1000 * 1000, plain_load, plain_store);
	uint32_t at = *(uint32_t *)c.pc;
	*ok = at == 0xd65f03c0;
	if (!*ok) {
		printf("  stopped at +%#llx on %08x, not RET\n", (unsigned long long)(c.pc - fn), at);
	}
	return c.x[0];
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
	struct {
		const char *name;
		uint64_t fn;
		int kind;
	} fns[] = {
		{ "AccelerateCrypto_ecb_AES_encrypt", AT(cc, cc_text, 0x223df7fd0), 0 },
		{ "AccelerateCrypto_ecb_AES_decrypt", AT(cc, cc_text, 0x223e2a8f0), 0 },
		{ "AccelerateCrypto_SHA1_compress", AT(cc, cc_text, 0x223dfc840), 1 },
		{ "AccelerateCrypto_SHA256_compress", AT(cc, cc_text, 0x223dfdd10), 2 },
		{ "libz crc32 (PMULL fold)", AT(z, z_text, 0x223a066f0), 3 },
	};
	for (unsigned f = 0; f < sizeof(fns) / sizeof(fns[0]); f++) {
		unsigned long long instrs = 0;
		int bad = 0;
		for (int r = 0; r < rounds && !bad; r++) {
			static uint8_t in[4096], key[256], out_cpu[4096], out_int[4096], st_cpu[64], st_int[64];
			arc4random_buf(in, sizeof in);
			arc4random_buf(key, sizeof key);
			unsigned count;
			int ok;
			uint64_t ret_cpu, ret_int;
			if (fns[f].kind == 0) {             /* (key, blocks, in, out); [key + 0xf0] = offset of the last round key */
				uint32_t rounds_ = (uint32_t[]){ 10, 12, 14 }[arc4random_uniform(3)];
				*(uint32_t *)(key + 0xf0) = 16 * rounds_;
				unsigned blocks = 1 + arc4random_uniform(13);
				memset(out_cpu, 0, sizeof out_cpu);
				memset(out_int, 0, sizeof out_int);
				ret_cpu = ((uint64_t (*)(void *, uint64_t, void *, void *))fns[f].fn)(key, blocks, in, out_cpu);
				ret_int = interpret(fns[f].fn, (uint64_t)key, blocks, (uint64_t)in, (uint64_t)out_int, &count, &ok);
				bad = !ok || compare(fns[f].name, out_cpu, out_int, 16 * blocks) || ret_cpu != ret_int;
			} else if (fns[f].kind == 1 || fns[f].kind == 2) { /* (state, blocks, data) */
				unsigned blocks = arc4random_uniform(9);
				arc4random_buf(st_cpu, sizeof st_cpu);
				memcpy(st_int, st_cpu, sizeof st_cpu);
				ret_cpu = ((uint64_t (*)(void *, uint64_t, void *))fns[f].fn)(st_cpu, blocks, in);
				ret_int = interpret(fns[f].fn, (uint64_t)st_int, blocks, (uint64_t)in, 0, &count, &ok);
				bad = !ok || compare(fns[f].name, st_cpu, st_int, sizeof st_cpu);
				(void)ret_cpu; (void)ret_int;
			} else {                             /* (crc, buf, len), len a multiple of 16 */
				uint32_t crc = arc4random();
				unsigned len = 16 * (1 + arc4random_uniform(64));
				ret_cpu = ((uint64_t (*)(uint64_t, void *, uint64_t))fns[f].fn)(crc, in, len);
				ret_int = interpret(fns[f].fn, crc, (uint64_t)in, len, 0, &count, &ok);
				bad = !ok || (uint32_t)ret_cpu != (uint32_t)ret_int;
				if (ok && bad) {
					printf("%s: CPU %08x interpreter %08x\n", fns[f].name, (uint32_t)ret_cpu, (uint32_t)ret_int);
				}
			}
			if (bad) {
				fails++;
			}
			instrs += count;
		}
		printf("%-36s %s, %d calls, %llu instructions interpreted to the RET\n", fns[f].name, bad ? "FAIL" : "same",
		    rounds, instrs);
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
	static uint8_t in[65536], out[65536], key[256], st[64];
	arc4random_buf(in, sizeof in);
	arc4random_buf(key, sizeof key);
	*(uint32_t *)(key + 0xf0) = 160;
	struct { const char *name; uint64_t fn; uint64_t a0, a1, a2, a3; size_t bytes; } b[] = {
		{ "AES-128 ECB, 1 block at a time", (uint64_t)cc + (0x223df7fd0 - 0x223df7000), (uint64_t)key, 1, (uint64_t)in, (uint64_t)out, 16 },
		{ "AES-128 ECB, 64 blocks", (uint64_t)cc + (0x223df7fd0 - 0x223df7000), (uint64_t)key, 64, (uint64_t)in, (uint64_t)out, 1024 },
		{ "SHA256, 64 blocks", (uint64_t)cc + (0x223dfdd10 - 0x223df7000), (uint64_t)st, 64, (uint64_t)in, 0, 4096 },
		{ "SHA1, 64 blocks", (uint64_t)cc + (0x223dfc840 - 0x223df7000), (uint64_t)st, 64, (uint64_t)in, 0, 4096 },
		{ "CRC32 fold, 4 KiB", (uint64_t)z + (0x223a066f0 - 0x223a01000), 0x12345678, (uint64_t)in, 4096, 0, 4096 },
	};
	for (unsigned k = 0; k < sizeof(b) / sizeof(b[0]); k++) {
		unsigned count = 0, reps = 0;
		int ok;
		double t0 = now_ns(), t1;
		do {
			interpret(b[k].fn, b[k].a0, b[k].a1, b[k].a2, b[k].a3, &count, &ok);
			reps++;
			t1 = now_ns();
		} while (t1 - t0 < 3e8);
		double per = (t1 - t0) / reps;
		printf("part 4: %-32s %6u instructions, %8.0f ns a call: %5.1f ns an instruction, %6.1f MB/s\n", b[k].name,
		    count, per, per / count, b[k].bytes * 1e3 / per);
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
