/*
 * tvpi: a sampling profiler of the window server's GL thread (boot-arg glprof=1). Every millisecond a thread of its
 * own stops the thread that last called into GL, reads its registers and walks its frame pointers, and lets it go
 * on; nothing is allocated or locked while it is stopped. Every 15 seconds it writes "glprof:" lines: of the samples,
 * how many were inside a GL call, and the functions they were in most (self) and under most (total).
 *
 * Functions of Mesa's library are named from /usr/local/lib/libOSMesa.8.syms ("OFFSET NAME" lines, sorted: the
 * unstripped library's, made by scripts/build-mesa.sh), others by dladdr().
 */
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "glprof.h"

#define DEPTH           24
#define PCS             (1 << 16)       /* distinct return addresses, kept */
#define REPORT_S        15

static volatile mach_port_t gl_thread;
static volatile pthread_t gl_pthread;
volatile int glprof_in_gl;
int glprof_on;

static struct pc_count {
	uintptr_t pc;
	uint32_t self, total;
} pcs[PCS];
static uint32_t samples, samples_in_gl, samples_lost, pcs_full;

/* the stacks of samples inside GL calls, their innermost STACK_DEPTH functions' return addresses */
#define STACKS          2048
#define STACK_DEPTH     12
static struct stack_count {
	uintptr_t pc[STACK_DEPTH];
	uint32_t count;
} stacks[STACKS];
static uint32_t stacks_full;

static void
count_stack(const uintptr_t *stack, int depth)
{
	uintptr_t key[STACK_DEPTH] = { 0 };
	uint64_t h = 1469598103934665603ull;

	for (int i = 0; i < STACK_DEPTH && i < depth; i++) {
		key[i] = stack[i];
		h = (h ^ stack[i]) * 1099511628211ull;
	}
	for (uint32_t i = 0, at = (uint32_t)h & (STACKS - 1); i < STACKS; i++, at = (at + 1) & (STACKS - 1)) {
		if (stacks[at].count == 0) {
			memcpy(stacks[at].pc, key, sizeof(key));
		}
		if (memcmp(stacks[at].pc, key, sizeof(key)) == 0) {
			stacks[at].count++;
			return;
		}
	}
	stacks_full++;
}

static int
by_count(const void *a, const void *b)
{
	const struct stack_count *x = a, *y = b;
	return x->count < y->count ? 1 : x->count > y->count ? -1 : 0;
}

/* Mesa's functions: offsets in the library, and their names */
static struct sym {
	uintptr_t offset;
	const char *name;
} *syms;
static size_t sym_count;
static uintptr_t mesa_base;

void
glprof_gl_thread(void)
{
	pthread_t self = pthread_self();

	if (gl_pthread != self) {
		gl_pthread = self;
		gl_thread = pthread_mach_thread_np(self);
	}
}

static void
count(uintptr_t pc, int self)
{
	uint32_t h = (uint32_t)((pc >> 2) * 2654435761u) & (PCS - 1);

	for (uint32_t i = 0; i < PCS; i++, h = (h + 1) & (PCS - 1)) {
		if (pcs[h].pc == pc || pcs[h].pc == 0) {
			pcs[h].pc = pc;
			pcs[h].self += self;
			pcs[h].total++;
			return;
		}
	}
	pcs_full++;
}

static void
syms_load(void)
{
	FILE *f = fopen("/usr/local/lib/libOSMesa.8.syms", "r");
	size_t room = 0;
	char line[512];

	for (uint32_t i = 0; i < _dyld_image_count(); i++) {
		const char *image = _dyld_get_image_name(i);

		if (image != NULL && strstr(image, "libOSMesa") != NULL) {
			mesa_base = (uintptr_t)_dyld_get_image_header(i);
		}
	}
	if (f == NULL) {
		return;
	}
	while (fgets(line, sizeof(line), f) != NULL) {
		char *end, *name;
		unsigned long long offset = strtoull(line, &end, 16);

		if (end == line) {
			continue;
		}
		while (*end == ' ') {
			end++;
		}
		end[strcspn(end, "\n")] = 0;
		if (sym_count == room) {
			room = room ? room * 2 : 16384;
			syms = realloc(syms, room * sizeof(*syms));
		}
		name = strdup(end);
		syms[sym_count].offset = (uintptr_t)offset;
		syms[sym_count].name = name;
		sym_count++;
	}
	fclose(f);
}

/* the function a return address is in: its start, its name, its library */
static uintptr_t
function_of(uintptr_t pc, const char **name, const char **image)
{
	Dl_info info;

	if (mesa_base != 0 && sym_count != 0 && pc >= mesa_base && pc - mesa_base < syms[sym_count - 1].offset + (1 << 20)) {
		uintptr_t offset = pc - mesa_base;
		size_t lo = 0, hi = sym_count;

		while (hi - lo > 1) {
			size_t mid = (lo + hi) / 2;
			if (syms[mid].offset <= offset) {
				lo = mid;
			} else {
				hi = mid;
			}
		}
		if (syms[lo].offset <= offset) {
			*name = syms[lo].name;
			*image = "Mesa";
			return mesa_base + syms[lo].offset;
		}
	}
	if (dladdr((void *)pc, &info) && info.dli_fname != NULL) {
		const char *slash = strrchr(info.dli_fname, '/');

		*image = slash != NULL ? slash + 1 : info.dli_fname;
		*name = info.dli_sname != NULL ? info.dli_sname : "?";
		return info.dli_saddr != NULL ? (uintptr_t)info.dli_saddr : pc;
	}
	*image = "?";
	*name = "?";
	return pc;
}

static struct fn_count {
	uintptr_t start;
	const char *name, *image;
	uint32_t self, total;
} fns[8192];

static int
by_self(const void *a, const void *b)
{
	const struct fn_count *x = a, *y = b;
	return x->self < y->self ? 1 : x->self > y->self ? -1 : 0;
}

static int
by_total(const void *a, const void *b)
{
	const struct fn_count *x = a, *y = b;
	return x->total < y->total ? 1 : x->total > y->total ? -1 : 0;
}

static void
report(void)
{
	size_t n = 0;
	char line[300];

	for (size_t i = 0; i < PCS; i++) {
		const char *name, *image;
		uintptr_t start;
		size_t j;

		if (pcs[i].pc == 0) {
			continue;
		}
		start = function_of(pcs[i].pc, &name, &image);
		for (j = 0; j < n && fns[j].start != start; j++) {
		}
		if (j == n) {
			if (n == sizeof(fns) / sizeof(fns[0])) {
				continue;
			}
			fns[n].start = start;
			fns[n].name = name;
			fns[n].image = image;
			fns[n].self = fns[n].total = 0;
			n++;
		}
		fns[j].self += pcs[i].self;
		/* (a function's total: the samples with it on the stack; recursion counts it more than once) */
		fns[j].total += pcs[i].total;
	}
	snprintf(line, sizeof(line), "glprof: %u samples, %u inside GL calls, %u not taken; %zu functions\n", samples,
	    samples_in_gl, samples_lost, n);
	write(2, line, strlen(line));
	qsort(fns, n, sizeof(fns[0]), by_self);
	for (size_t i = 0; i < n && i < 30 && fns[i].self != 0; i++) {
		snprintf(line, sizeof(line), "glprof: self  %5.1f%% %-60.60s %s\n", 100.0 * fns[i].self / (samples ? samples : 1),
		    fns[i].name, fns[i].image);
		write(2, line, strlen(line));
	}
	qsort(fns, n, sizeof(fns[0]), by_total);
	for (size_t i = 0; i < n && i < 45 + 0; i++) {
		snprintf(line, sizeof(line), "glprof: total %5.1f%% %-60.60s %s\n", 100.0 * fns[i].total / (samples ? samples : 1),
		    fns[i].name, fns[i].image);
		write(2, line, strlen(line));
	}
	/* the stacks inside GL calls seen most, innermost first, as functions (several samples of one function merged) */
	static struct stack_count merged[STACKS];
	size_t m = 0;
	for (size_t i = 0; i < STACKS; i++) {
		struct stack_count named = { .count = stacks[i].count };
		const char *name, *image;
		size_t j;

		if (stacks[i].count == 0) {
			continue;
		}
		for (int k = 0; k < STACK_DEPTH; k++) {
			named.pc[k] = stacks[i].pc[k] != 0 ? function_of(stacks[i].pc[k], &name, &image) : 0;
		}
		for (j = 0; j < m && memcmp(merged[j].pc, named.pc, sizeof(named.pc)) != 0; j++) {
		}
		if (j == m) {
			merged[m++] = named;
		} else {
			merged[j].count += named.count;
		}
	}
	qsort(merged, m, sizeof(merged[0]), by_count);
	for (size_t i = 0; i < m && i < 25; i++) {
		char text[1200];
		int used = snprintf(text, sizeof(text), "glprof: stack %4.1f%%", 100.0 * merged[i].count / (samples ? samples : 1));

		for (int k = 0; k < STACK_DEPTH && merged[i].pc[k] != 0 && used < (int)sizeof(text) - 2; k++) {
			const char *name, *image;
			(void)function_of(merged[i].pc[k], &name, &image);
			used += snprintf(text + used, sizeof(text) - (size_t)used, " %s%s", k ? "< " : "", name);
		}
		if (used > (int)sizeof(text) - 2) {
			used = (int)sizeof(text) - 2;
		}
		text[used++] = '\n';
		write(2, text, (size_t)used);
	}
	memset(stacks, 0, sizeof(stacks));
	memset(pcs, 0, sizeof(pcs));
	samples = samples_in_gl = samples_lost = pcs_full = stacks_full = 0;
}

static void *
sampler(void *unused)
{
	time_t last_report = time(NULL);
	(void)unused;

	syms_load();
	for (;;) {
		mach_port_t thread = gl_thread;
		uintptr_t stack[DEPTH];
		int depth = 0, in_gl;

		usleep(1000);
		if (thread == MACH_PORT_NULL || thread == pthread_mach_thread_np(pthread_self())) {
			continue;
		}
		pthread_t pt = gl_pthread;
		uintptr_t top = (uintptr_t)pthread_get_stackaddr_np(pt), bottom = top - pthread_get_stacksize_np(pt);

		if (thread_suspend(thread) != KERN_SUCCESS) {
			samples_lost++;
			continue;
		}
		arm_thread_state64_t state;
		mach_msg_type_number_t n = ARM_THREAD_STATE64_COUNT;
		if (thread_get_state(thread, ARM_THREAD_STATE64, (thread_state_t)&state, &n) == KERN_SUCCESS) {
			uintptr_t fp = (uintptr_t)arm_thread_state64_get_fp(state);

			stack[depth++] = (uintptr_t)arm_thread_state64_get_pc(state) & 0x7fffffffffULL;
			stack[depth++] = (uintptr_t)arm_thread_state64_get_lr(state) & 0x7fffffffffULL;
			while (depth < DEPTH && fp >= bottom && fp + 16 <= top && (fp & 7) == 0) {
				uintptr_t next = ((uintptr_t *)fp)[0], ret = ((uintptr_t *)fp)[1] & 0x7fffffffffULL;

				if (ret != stack[depth - 1]) {
					stack[depth++] = ret;
				}
				if (next <= fp) {
					break;
				}
				fp = next;
			}
		}
		in_gl = glprof_in_gl;
		thread_resume(thread);
		if (depth == 0) {
			samples_lost++;
			continue;
		}
		samples++;
		samples_in_gl += in_gl != 0;
		if (in_gl) {
			count_stack(stack, depth);
		}
		/* (each address once per sample for its total; the first is where it was) */
		for (int i = 0; i < depth; i++) {
			int seen = 0;
			for (int j = 0; j < i; j++) {
				seen |= stack[j] == stack[i];
			}
			if (!seen) {
				count(stack[i], i == 0);
			}
		}
		if (time(NULL) - last_report >= REPORT_S) {
			last_report = time(NULL);
			report();
		}
	}
	return NULL;
}

void
glprof_start(void)
{
	pthread_t thread;
	pthread_attr_t attr;

	pthread_attr_init(&attr);
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	if (pthread_create(&thread, &attr, sampler, NULL) == 0) {
		write(2, "glprof: sampling the GL thread every millisecond\n", 49);
	}
}
