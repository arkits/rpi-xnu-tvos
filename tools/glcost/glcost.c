/*
 * glcost: a QEMU TCG plugin that says what each of the window server's GL calls costs a Cortex-A72, by what it runs:
 * instructions, and the misses of a model of the Pi 4's caches (48 KB 3-way L1I, 32 KB 2-way L1D, 1 MB 16-way L2 that
 * the four processors share) and of its second-level TLB (1024 entries, 4 KB pages). QEMU's own times say nothing.
 *
 * userland/eagl marks the calls: HINT #100 with the entry's offset in x1 when one begins, HINT #101 when it ends
 * (both are NOPs to a processor). A call during which the processor went to another thread is left out.
 *
 * The kernel's DC, IC and TLBI instructions are counted by place; those on everything at once empty the model too.
 * No prefetcher is modelled, so a run over memory in order looks dearer than it is; accesses to write-combined memory
 * look like cached ones.
 * Args: log=<file>, start=<calls before counting> (default 20000)
 */
#include <glib.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <qemu-plugin.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

#define VCPUS   8
#define SLOTS   0x440
#define DRAW    (0x220 / 8)
#define TRAIL   60000

struct cache { unsigned sets, ways; uint64_t *tag; uint32_t *used; uint32_t clock; };
struct counts { uint64_t runs, insns, l1i, l1d, l2, tlb; };
struct block { uint64_t va; uint32_t insns, lines; bool kernel; struct counts draws, others; struct block *next; uint64_t line[]; };
struct step { struct block *b; uint16_t l1i, l1d, l2, tlb; };
struct vcpu {
	struct qemu_plugin_register *thread, *x[32];
	GByteArray *buf;
	struct cache l1i, l1d, tlb;
	int slot; bool spoilt, was_kernel;
	uint64_t owner; unsigned steps; struct step *step;
};
/* a DC, IC, AT or TLBI instruction: how often it ran, and in how many calls */
struct upkeep { uint64_t va; uint32_t word; uint64_t runs, in_calls; struct upkeep *next; };
struct sample { uint32_t user, kernel, l1i, l1d, l2, tlb; };

static struct vcpu vcpus[VCPUS];
static struct cache l2;
static struct block *blocks;
static struct upkeep *upkeeps;
static GMutex lock;
static GArray *samples[SLOTS];
static uint64_t calls, left_out, start = 20000;
static volatile bool on;
static FILE *out;

static void cache_make(struct cache *c, unsigned entries, unsigned ways)
{
	c->sets = entries / ways, c->ways = ways;
	c->tag = g_new0(uint64_t, entries), c->used = g_new0(uint32_t, entries);
}

static bool cache_hit(struct cache *c, uint64_t key)
{
	unsigned at = (unsigned)(key % c->sets) * c->ways, old = at;

	c->clock++;
	for (unsigned i = at; i < at + c->ways; i++) {
		if (c->tag[i] == key + 1) {
			c->used[i] = c->clock;
			return true;
		}
		if ((int32_t)(c->used[i] - c->used[old]) < 0) old = i;
	}
	c->tag[old] = key + 1;
	c->used[old] = c->clock;
	return false;
}

static uint64_t reg(struct vcpu *v, struct qemu_plugin_register *r)
{
	uint64_t value = 0;

	if (r == NULL) return 0;
	g_byte_array_set_size(v->buf, 0);
	if (qemu_plugin_read_register(r, v->buf) && v->buf->len >= 8) memcpy(&value, v->buf->data, 8);
	return value;
}

static void cache_empty(struct cache *c)
{
	memset(c->tag, 0, (size_t)c->sets * c->ways * sizeof(c->tag[0]));
}

/* What the kernel does to the caches is done to the model's too. (By set and way: a walk begins with set and way 0.) */
static void upkeep_cb(unsigned cpu, void *ud)
{
	struct vcpu *v = &vcpus[cpu];
	struct upkeep *u = ud;
	uint32_t op = u->word >> 5 & 0x3fff, crn = op >> 7 & 15, crm = op >> 3 & 15, op2 = op & 7, op1 = op >> 11;

	if (!on) return;
	__atomic_add_fetch(&u->runs, 1, __ATOMIC_RELAXED);
	if (v->slot >= 0) __atomic_add_fetch(&u->in_calls, 1, __ATOMIC_RELAXED);
	if (crn == 8 && ((op1 == 0 && (op2 == 0 || op2 == 4)) || op1 == 4)) {            /* TLBI VMALLE1(IS), ... */
		for (unsigned i = 0; i < VCPUS; i++) {
			if (vcpus[i].tlb.tag != NULL && (i == cpu || crm == 3)) cache_empty(&vcpus[i].tlb);
		}
	} else if (crn == 8 && op1 == 0 && op2 == 2) {                                  /* TLBI ASIDE1(IS): (all of it here) */
		for (unsigned i = 0; i < VCPUS; i++) {
			if (vcpus[i].tlb.tag != NULL && (i == cpu || crm == 3)) cache_empty(&vcpus[i].tlb);
		}
	} else if (crn == 7 && op1 == 0 && (crm == 1 || crm == 5) && op2 == 0) {        /* IC IALLUIS, IALLU */
		for (unsigned i = 0; i < VCPUS; i++) {
			if (vcpus[i].l1i.tag != NULL && (i == cpu || crm == 1)) cache_empty(&vcpus[i].l1i);
		}
	} else if (crn == 7 && op1 == 0 && (crm == 14 || crm == 6) && op2 == 2) {       /* DC CISW, ISW */
		uint64_t which = reg(v, v->x[u->word & 31]);

		if ((which & 0xfffffff0) == 0) cache_empty((which >> 1 & 7) == 0 ? &v->l1d : &l2);
	}
}

static void enter_cb(unsigned cpu, void *ud)
{
	struct vcpu *v = &vcpus[cpu];

	if (__atomic_add_fetch(&calls, 1, __ATOMIC_RELAXED) == start) {
		on = true;
		fprintf(stderr, "glcost: counting\n");
	}
	if (!on) return;
	v->slot = (int)(reg(v, v->x[1]) & 0xffffffff) / 8;
	v->owner = reg(v, v->thread);
	v->spoilt = v->slot >= SLOTS;
	v->steps = 0;
}

static void leave_cb(unsigned cpu, void *ud)
{
	struct vcpu *v = &vcpus[cpu];
	int slot = v->slot;
	struct sample s = { 0 };

	v->slot = -1;
	if (slot < 0) return;
	if (v->spoilt || v->owner != reg(v, v->thread)) {
		__atomic_add_fetch(&left_out, 1, __ATOMIC_RELAXED);
		return;
	}
	g_mutex_lock(&lock);
	for (unsigned i = 0; i < v->steps; i++) {
		struct step *t = &v->step[i];
		struct counts *c = slot == DRAW ? &t->b->draws : &t->b->others;

		c->runs++, c->insns += t->b->insns, c->l1i += t->l1i, c->l1d += t->l1d, c->l2 += t->l2, c->tlb += t->tlb;
		*(t->b->kernel ? &s.kernel : &s.user) += t->b->insns;
		s.l1i += t->l1i, s.l1d += t->l1d, s.l2 += t->l2, s.tlb += t->tlb;
	}
	if (samples[slot] == NULL) samples[slot] = g_array_new(FALSE, FALSE, sizeof(struct sample));
	g_array_append_val(samples[slot], s);
	g_mutex_unlock(&lock);
}

static void block_cb(unsigned cpu, void *ud)
{
	struct vcpu *v = &vcpus[cpu];
	struct block *b = ud;
	struct step here = { b, 0, 0, 0, 0 };

	if (!on) return;
	if (v->slot >= 0 && v->was_kernel && !b->kernel && reg(v, v->thread) != v->owner) v->spoilt = true;
	v->was_kernel = b->kernel;
	here.tlb += !cache_hit(&v->tlb, b->va >> 12);
	for (unsigned i = 0; i < b->lines; i++) {
		if (!cache_hit(&v->l1i, b->line[i])) {
			here.l1i++;
			here.l2 += !cache_hit(&l2, b->line[i]);
		}
	}
	if (v->slot >= 0 && !v->spoilt) {
		if (v->steps == TRAIL) v->spoilt = true;
		else v->step[v->steps++] = here;
	}
}

static void mem_cb(unsigned cpu, qemu_plugin_meminfo_t info, uint64_t va, void *ud)
{
	struct vcpu *v = &vcpus[cpu];
	struct qemu_plugin_hwaddr *hw;
	bool l1, second = false, tlb;
	uint64_t line;

	if (!on || (hw = qemu_plugin_get_hwaddr(info, va)) == NULL || qemu_plugin_hwaddr_is_io(hw)) return;
	line = qemu_plugin_hwaddr_phys_addr(hw) >> 6;
	tlb = !cache_hit(&v->tlb, va >> 12);
	l1 = !cache_hit(&v->l1d, line);
	if (l1) second = !cache_hit(&l2, line);
	if (v->slot >= 0 && !v->spoilt && v->steps > 0) {
		struct step *t = &v->step[v->steps - 1];
		t->l1d += l1, t->l2 += second, t->tlb += tlb;
	}
}

static void trans_cb(struct qemu_plugin_tb *tb, void *ud)
{
	size_t n = qemu_plugin_tb_n_insns(tb);
	struct block *b = g_malloc0(sizeof(*b) + (n + 1) * 8);
	uint64_t last = ~0ULL;

	b->va = qemu_plugin_tb_vaddr(tb);
	b->insns = (uint32_t)n;
	b->kernel = b->va >> 63;
	for (size_t i = 0; i < n; i++) {
		struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, i);
		uint64_t va = qemu_plugin_insn_vaddr(insn), pa;
		uint32_t word = 0;

		if (va >> 6 != last) {
			last = va >> 6;
			b->line[b->lines++] = (qemu_plugin_translate_vaddr(va, &pa) ? pa : va) >> 6;
		}
		qemu_plugin_insn_data(insn, &word, 4);
		if (word == 0xd503201fu + (100u << 5)) {
			qemu_plugin_register_vcpu_insn_exec_cb(insn, enter_cb, QEMU_PLUGIN_CB_R_REGS, NULL);
		} else if (word == 0xd503201fu + (101u << 5)) {
			qemu_plugin_register_vcpu_insn_exec_cb(insn, leave_cb, QEMU_PLUGIN_CB_R_REGS, NULL);
		}
		if ((word & 0xfff80000) == 0xd5080000 && ((word >> 12 & 15) == 7 || (word >> 12 & 15) == 8)) {
			struct upkeep *u = g_new0(struct upkeep, 1);

			u->va = va, u->word = word;
			g_mutex_lock(&lock);
			u->next = upkeeps, upkeeps = u;
			g_mutex_unlock(&lock);
			qemu_plugin_register_vcpu_insn_exec_cb(insn, upkeep_cb, QEMU_PLUGIN_CB_R_REGS, u);
		}
		qemu_plugin_register_vcpu_mem_cb(insn, mem_cb, QEMU_PLUGIN_CB_NO_REGS, QEMU_PLUGIN_MEM_RW, b);
	}
	g_mutex_lock(&lock);
	b->next = blocks, blocks = b;
	g_mutex_unlock(&lock);
	qemu_plugin_register_vcpu_tb_exec_cb(tb, block_cb, QEMU_PLUGIN_CB_R_REGS, b);
}

static void vcpu_init(unsigned cpu, void *ud)
{
	struct vcpu *v = &vcpus[cpu];
	GArray *r = qemu_plugin_get_registers();

	v->buf = g_byte_array_new();
	v->slot = -1;
	v->step = g_new(struct step, TRAIL);
	cache_make(&v->l1i, 768, 3), cache_make(&v->l1d, 512, 2), cache_make(&v->tlb, 1024, 4);
	for (unsigned i = 0; i < r->len; i++) {
		qemu_plugin_reg_descriptor *d = &g_array_index(r, qemu_plugin_reg_descriptor, i);
		if (strcasecmp(d->name, "TPIDR_EL1") == 0) v->thread = d->handle;
		if (d->name[0] == 'x' && d->name[1] >= '0' && d->name[1] <= '9' && atoi(d->name + 1) < 31) v->x[atoi(d->name + 1)] = d->handle;
	}
	if (v->thread == NULL || v->x[1] == NULL) fprintf(stderr, "glcost: cpu %u: no TPIDR_EL1 or x1\n", cpu);
	g_array_free(r, TRUE);
}

static int by_user(const void *a, const void *b)
{
	const struct sample *x = a, *y = b;
	uint32_t p = x->user + x->kernel, q = y->user + y->kernel;
	return p < q ? -1 : p > q;
}

static void at_exit(void *ud)
{
	on = false;
	fprintf(out, "# %" PRIu64 " calls, %" PRIu64 " left out (another thread ran)\n", calls, left_out);
	for (unsigned i = 0; i < SLOTS; i++) {
		struct sample *s, t = { 0 };
		uint64_t sum[6] = { 0 };
		guint n;

		if (samples[i] == NULL) continue;
		s = (struct sample *)samples[i]->data, n = samples[i]->len;
		for (guint k = 0; k < n; k++) {
			sum[0] += s[k].user, sum[1] += s[k].kernel, sum[2] += s[k].l1i, sum[3] += s[k].l1d, sum[4] += s[k].l2, sum[5] += s[k].tlb;
		}
		qsort(s, n, sizeof(*s), by_user);
		t = s[n / 2];
		fprintf(out, "slot %#x %u", i * 8, n);
		for (int k = 0; k < 6; k++) fprintf(out, " %" PRIu64, sum[k]);
		fprintf(out, " median %u %u\n", t.user, t.kernel);
	}
	for (struct block *b = blocks; b != NULL; b = b->next) {
		for (int d = 0; d < 2; d++) {
			struct counts *c = d ? &b->others : &b->draws;
			if (c->runs) fprintf(out, "block %s %#" PRIx64 " %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 "\n",
			    d ? "other" : "draw", b->va, c->runs, c->insns, c->l1i, c->l1d, c->l2, c->tlb);
		}
	}
	for (struct upkeep *u = upkeeps; u != NULL; u = u->next) {
		if (u->runs) fprintf(out, "upkeep %#x %#" PRIx64 " %" PRIu64 " %" PRIu64 "\n", u->word, u->va, u->runs, u->in_calls);
	}
	fclose(out);
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id, const qemu_info_t *info, int argc, char **argv)
{
	out = stderr;
	for (int i = 0; i < argc; i++) {
		if (strncmp(argv[i], "log=", 4) == 0) out = fopen(argv[i] + 4, "w");
		else if (strncmp(argv[i], "start=", 6) == 0) start = strtoull(argv[i] + 6, NULL, 0);
	}
	if (out == NULL) return -1;
	cache_make(&l2, 16384, 16);
	qemu_plugin_register_vcpu_init_cb(id, vcpu_init, NULL);
	qemu_plugin_register_vcpu_tb_trans_cb(id, trans_cb, NULL);
	qemu_plugin_register_atexit_cb(id, at_exit, NULL);
	return 0;
}
