/*
 * cachecheck: a QEMU TCG plugin that finds cache-maintenance bugs QEMU hides.
 *
 * QEMU has no caches: every store is visible to every later load. A real
 * Cortex-A72 (Raspberry Pi 4) has write-back data caches, and an access made
 * with the MMU or data cache off goes straight to RAM. So a value one core
 * stores through a cacheable mapping is invisible to an MMU-off reader (another
 * core in its reset path, a loader stage, firmware) until a DC CVAC/CIVAC or a
 * set/way clean pushes it to the Point of Coherency.
 *
 * Model, per 64-byte physical line:
 *   - a cacheable store marks the 8-byte words it writes dirty (not at PoC,
 *     not at PoU), and records the line's writing vCPU, PC and data VA;
 *   - DC CVAC/CIVAC/CVAP/CVADP clean it; DC CVAU cleans to PoU only;
 *     DC IVAC discards it (reported: the dirty data is lost);
 *   - DC CSW/CISW by vCPU c cleans every line c dirtied (level 0: PoU only);
 *   - DC ZVA zeroes 64 bytes like a store.
 * Reported:
 *   STALE_READ    MMU/D-cache-off load of a dirty line (reads old RAM)
 *   STALE_FETCH   MMU/I-cache-off instruction fetch of a dirty line
 *   IFETCH_NOPOU  instruction fetch of a line not cleaned to PoU
 *   UNCACHED_OVER uncached store to a dirty line (a later eviction undoes it)
 *   IVAC_DROP     DC IVAC on a dirty line
 * With genet=<pa> (the Pi 4's GENET Ethernet, 0xfd580000), the DMA buffers of its
 * default rings (ring 16) are checked too, from the driver's stores to the
 * descriptor and index registers; GENET's DMA does not snoop the A72's caches:
 *   DMA_TX_DIRTY  a transmit buffer handed to GENET (TDMA_PROD_INDEX) with
 *                 lines not cleaned to PoC: GENET sends what RAM had
 *   DMA_RX_DIRTY  a receive buffer handed to GENET (its descriptor, or
 *                 RDMA_CONS_INDEX) with dirty lines: an eviction later
 *                 overwrites what GENET wrote
 *   DMA_RX_STALE  a cached load from a receive buffer handed to GENET with
 *                 no DC CIVAC/IVAC of the line since: it may read old data
 * With dma=1 (needs patches/qemu-dma-check.patch in QEMU: scripts/build-qemu.sh) every device's own accesses to RAM
 * (xHCI, GENET, the mailbox, the V3D's lists) are checked, and memory types are the page tables' (no nc= needed):
 *   DEV_READ      a device read a line whose newest bytes were only in a cache
 *   DEV_WRITE     a device wrote a line that was dirty in a cache: an eviction would undo it
 *   DEV_STALE     a cached load of a line a device wrote, with no DC CIVAC/IVAC since
 *   GPU_DIRTY     dirty lines in memory the V3D's page table maps, when it was given work (looked at every 8th job)
 * swclean=0: cleans by set and way count for nothing (what is right only thanks to them shows).
 * noclean=1: no DC by address counts either (a control: everything that needs one must be reported).
 * wccached=1: memory mapped "normal, not cached" counts as cached (a control for a driver that shares such memory with a
 *           device: it must be reported, as if the driver had mapped it like all other memory).
 * The model has no evictions, so it is conservative: a report means the code
 * relies on luck (an eviction) on real hardware. Stores through Device
 * mappings of RAM (e.g. ml_io_map) are not visible to the plugin and show up
 * as false positives; triage those by the writer PC.
 *
 * Args: log=<file> (default stderr), max=<unique reports, default 400>,
 *       nc=<pa>+<len> (repeatable): RAM the guest maps Device/Non-cacheable,
 *       genet=<pa>: check GENET's DMA buffers (above)
 */
#include <glib.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <qemu-plugin.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

#define LINE_SHIFT 6
#define PA_LIMIT (8ULL << 30)
#define NLINES (PA_LIMIT >> LINE_SHIFT)
#define MAX_VCPUS 8

/* Dirtiness is tracked per 8-byte word, so a store to a neighbour in the
 * same line does not make already-cleaned bytes look stale (that is how
 * real write-back works: RAM keeps the bytes as of the last clean). */
static uint8_t *pm;        /* words not yet at the Point of Coherency */
static uint8_t *um;        /* words not yet at the Point of Unification */
static uint8_t *hold;      /* vCPU whose cache holds the line */
static uint32_t *ep;       /* write epoch, for set/way cleans */
static uint64_t *wpc;      /* writer PC */
static uint64_t *wva;      /* writer data VA */
static uint64_t *cpc;      /* PC of the last clean of the line */
static uint64_t dcount[8], xlate_fail;
/* Physical ranges the guest writes only through Device/Non-cacheable
 * mappings, which the plugin cannot see (e.g. the Pi spin table, written by
 * XNU through ml_io_map). Stores there are not marked dirty. */
static uint64_t nc_lo[8], nc_hi[8];
static int nnc;
/* caller=<pc>: for stores at these PCs (e.g. inside memcpy), record LR. */
static uint64_t caller_pc[8];
static int ncaller;
static uint64_t *wlr, *wlr2, *wlr3;
static uint32_t gepoch = 1;
static uint32_t poc_ep[MAX_VCPUS], pou_ep[MAX_VCPUS];

typedef struct {
    struct qemu_plugin_register *x[31], *cpsr, *sctlr[4];
    GByteArray *buf;
    int el;
    bool dcached, icached;
} vcpu_t;
static vcpu_t vc[MAX_VCPUS];

static FILE *out;
static GMutex lock;
static GHashTable *seen;
static unsigned max_reports = 400, nreports;
#define NKINDS 12
static uint64_t counts[NKINDS];
static const char *kname[] = {"STALE_READ", "STALE_FETCH", "IFETCH_NOPOU",
                              "UNCACHED_OVER", "IVAC_DROP", "DMA_TX_DIRTY",
                              "DMA_RX_DIRTY", "DMA_RX_STALE", "DEV_READ",
                              "DEV_WRITE", "DEV_STALE", "GPU_DIRTY"};

typedef struct { int op, rt; uint64_t pc; } dc_t;
enum { DC_NONE, DC_CLEAN, DC_CLEAN_POU, DC_INVAL, DC_ZVA, DC_SW_CLEAN, DC_SW_INVAL, DC_CLEAN_INVAL };

static uint64_t rreg(vcpu_t *v, struct qemu_plugin_register *r)
{
    if (!r) {
        return 0;
    }
    g_byte_array_set_size(v->buf, 0);
    if (!qemu_plugin_read_register(r, v->buf) || v->buf->len < 4) {
        return 0;
    }
    uint64_t val = 0;
    memcpy(&val, v->buf->data, v->buf->len < 8 ? v->buf->len : 8);
    return val;
}

static inline uint8_t eff_poc(uint64_t l)
{
    return ep[l] > poc_ep[hold[l]] ? pm[l] : 0;
}

static inline uint8_t eff_pou(uint64_t l)
{
    unsigned h = hold[l];
    return (ep[l] > poc_ep[h] && ep[l] > pou_ep[h]) ? um[l] : 0;
}

/* Words of line l touched by [pa, pa + size). */
static inline uint8_t wmask(uint64_t l, uint64_t pa, unsigned size)
{
    uint64_t lo = l << LINE_SHIFT, hi = lo + 64;
    uint64_t a = pa > lo ? pa : lo, b = pa + size < hi ? pa + size : hi;
    unsigned w0 = (a - lo) >> 3, w1 = (b - 1 - lo) >> 3;
    return (uint8_t)(((2u << w1) - 1) & ~((1u << w0) - 1));
}

static inline void mark_dirty(uint64_t l, uint8_t m, unsigned cpu,
                              uint64_t pc, uint64_t va)
{
    pm[l] = eff_poc(l) | m;
    um[l] = eff_pou(l) | m;
    hold[l] = cpu;
    ep[l] = gepoch;
    wpc[l] = pc;
    wva[l] = va;
    wlr[l] = wlr2[l] = wlr3[l] = 0;
}

static void report(int kind, unsigned cpu, uint64_t pc, uint64_t va, uint64_t pa)
{
    uint64_t l = pa >> LINE_SHIFT;
    __atomic_fetch_add(&counts[kind], 1, __ATOMIC_RELAXED);
    g_mutex_lock(&lock);
    uint64_t key = (pc << 3) ^ kind ^ (wpc[l] << 20);
    if (!g_hash_table_contains(seen, (gpointer)(uintptr_t)key) &&
        nreports < max_reports) {
        g_hash_table_add(seen, (gpointer)(uintptr_t)key);
        nreports++;
        fprintf(out, "%-13s cpu%u EL%d pc=%016" PRIx64 " va=%016" PRIx64
                " pa=%09" PRIx64 " | written by cpu%u pc=%016" PRIx64
                " va=%016" PRIx64 " lr=%016" PRIx64 " %016" PRIx64 " %016" PRIx64
                " | last clean pc=%016" PRIx64 "\n",
                kname[kind], cpu, vc[cpu].el, pc, va, pa, hold[l],
                wpc[l], wva[l], wlr[l], wlr2[l], wlr3[l], cpc[l]);
        fflush(out);
    }
    g_mutex_unlock(&lock);
}

static void tb_exec(unsigned cpu, void *ud)
{
    vcpu_t *v = &vc[cpu];
    int el = (rreg(v, v->cpsr) >> 2) & 3;
    uint64_t sctlr = rreg(v, v->sctlr[el ? el : 1]);
    v->el = el;
    bool m = sctlr & 1;
    v->dcached = m && (sctlr & (1 << 2));
    v->icached = sctlr & (1 << 12);
}

/* GENET (genet=<pa>): the default rings' descriptors as the driver writes them. */
#define G_RDMA 0x2000
#define G_TDMA 0x4000
#define G_DESC 12
#define G_NDESC 256
#define G_RING(base) ((base) + G_NDESC * G_DESC + 16 * 0x40)
static uint64_t genet_pa;
static GMutex glock;
static struct { uint64_t addr; uint32_t ls; bool pending; } gtx[G_NDESC];
static uint64_t grx[G_NDESC];
static unsigned g_rx_ptr, g_rx_first, g_rx_last = G_NDESC - 1, g_rx_bufsize = 2048;
static uint32_t g_rx_cons;
static bool g_rx_cons_set;
static uint8_t *dmaown;    /* lines of receive buffers GENET owns, not invalidated since */

static void genet_check_dirty(int kind, unsigned cpu, uint64_t pc, uint64_t pa, unsigned len)
{
    for (uint64_t l = pa >> LINE_SHIFT; len && l <= (pa + len - 1) >> LINE_SHIFT && l < NLINES; l++) {
        if (eff_poc(l) & wmask(l, pa, len)) {
            report(kind, cpu, pc, pa, pa);
        }
        if (kind == 6) {
            dmaown[l] = 1;
        }
    }
}

static void genet_rx_handoff(unsigned d, unsigned cpu, uint64_t pc)
{
    if (grx[d]) {
        genet_check_dirty(6, cpu, pc, grx[d], g_rx_bufsize);
    }
}

static void genet_store(unsigned cpu, uint64_t pc, uint64_t off, uint32_t v)
{
    if (off >= G_TDMA && off < G_TDMA + G_NDESC * G_DESC) {
        unsigned d = (off - G_TDMA) / G_DESC, w = (off - G_TDMA) % G_DESC;
        if (w == 4) {
            gtx[d].addr = (gtx[d].addr & ~0xffffffffULL) | v;
        } else if (w == 8) {
            gtx[d].addr = (gtx[d].addr & 0xffffffffULL) | ((uint64_t)(v & 0xff) << 32);
        } else {
            gtx[d].ls = v;
            gtx[d].pending = true;
        }
    } else if (off == G_RING(G_TDMA) + 0x0c) {                /* TDMA_PROD_INDEX */
        for (unsigned d = 0; d < G_NDESC; d++) {
            if (gtx[d].pending) {
                gtx[d].pending = false;
                genet_check_dirty(5, cpu, pc, gtx[d].addr, (gtx[d].ls >> 16) & 0xfff);
            }
        }
    } else if (off >= G_RDMA && off < G_RDMA + G_NDESC * G_DESC) {
        unsigned d = (off - G_RDMA) / G_DESC, w = (off - G_RDMA) % G_DESC;
        if (w == 4) {
            grx[d] = (grx[d] & ~0xffffffffULL) | v;
        } else if (w == 8) {
            grx[d] = (grx[d] & 0xffffffffULL) | ((uint64_t)(v & 0xff) << 32);
        } else {
            genet_rx_handoff(d, cpu, pc);                   /* a descriptor (re)armed */
        }
    } else if (off == G_RING(G_RDMA) + 0x00) {                /* RDMA_WRITE_PTR */
        g_rx_ptr = (v / 3) % G_NDESC;
    } else if (off == G_RING(G_RDMA) + 0x10) {                /* DMA_RING_BUF_SIZE */
        g_rx_bufsize = (v & 0xffff) ? (v & 0xffff) : 2048;
    } else if (off == G_RING(G_RDMA) + 0x14) {                /* DMA_START_ADDR */
        g_rx_first = (v / 3) % G_NDESC;
    } else if (off == G_RING(G_RDMA) + 0x1c) {                /* DMA_END_ADDR */
        g_rx_last = (v / 3) % G_NDESC;
    } else if (off == G_RING(G_RDMA) + 0x0c) {                /* RDMA_CONS_INDEX: buffers back */
        if (g_rx_cons_set) {
            unsigned n = (v - g_rx_cons) & 0xffff;
            for (unsigned k = 0; k < n && k < G_NDESC; k++) {
                genet_rx_handoff(g_rx_ptr, cpu, pc);
                g_rx_ptr = g_rx_ptr >= g_rx_last ? g_rx_first : g_rx_ptr + 1;
            }
        }
        g_rx_cons = v;
        g_rx_cons_set = true;
    }
}

/* dma=1 */
static bool dma_on, sw_clean = true, no_clean, wc_cached;
static uint8_t *devown;    /* lines a device wrote, not invalidated since */
static uint64_t dev_reads, dev_writes, dev_read_bytes, dev_write_bytes, gpu_looks, gpu_pages;

static void dma_hook(uint64_t pa, uint64_t len, bool is_write)
{
    __atomic_fetch_add(is_write ? &dev_writes : &dev_reads, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(is_write ? &dev_write_bytes : &dev_read_bytes, len, __ATOMIC_RELAXED);
    if (!len || pa + len > PA_LIMIT) {
        return;
    }
    for (uint64_t l = pa >> LINE_SHIFT; l <= (pa + len - 1) >> LINE_SHIFT; l++) {
        uint64_t lo = l << LINE_SHIFT;
        uint64_t a = pa > lo ? pa : lo, b = pa + len < lo + 64 ? pa + len : lo + 64;
        uint8_t dirty = eff_poc(l);
        if (is_write ? dirty != 0 : (dirty & wmask(l, a, b - a)) != 0) {
            report(is_write ? 9 : 8, 0, 0, a, a);
        }
        if (is_write) {
            devown[l] = 1;
        }
    }
}

/* The V3D was given a list: is anything it can reach still in a cache? */
static uint32_t v3d_pt;
static void v3d_store(unsigned cpu, uint64_t pc, uint64_t pa, uint32_t v)
{
    static unsigned jobs;
    static GMutex one;

    if (pa == 0xfec01204) {
        v3d_pt = v;
    } else if ((pa == 0xfec04168 || pa == 0xfec0416c) && v3d_pt && __atomic_fetch_add(&jobs, 1, __ATOMIC_RELAXED) % 8 == 0) {
        GByteArray *b = g_byte_array_new();
        g_mutex_lock(&one);
        gpu_looks++;
        for (unsigned part = 0; part < 1024; part++) {           /* 4 MB of table, 4 KB at a time */
            g_byte_array_set_size(b, 0);
            if (qemu_plugin_read_memory_hwaddr(((uint64_t)v3d_pt << 12) + part * 4096, b, 4096) != QEMU_PLUGIN_HWADDR_OPERATION_OK) {
                break;
            }
            const uint32_t *pte = (const uint32_t *)b->data;
            for (unsigned i = 0; i < 1024; i++) {
                uint64_t page = (uint64_t)(pte[i] & 0xffffff) << 12;
                if (!(pte[i] & (1u << 28)) || page >= PA_LIMIT) {
                    continue;
                }
                gpu_pages++;
                for (uint64_t l = page >> LINE_SHIFT; l < (page + 4096) >> LINE_SHIFT; l++) {
                    if (pm[l] && eff_poc(l)) {
                        report(11, cpu, pc, ((uint64_t)part * 1024 + i) << 12, l << LINE_SHIFT);
                        break;
                    }
                }
            }
        }
        g_mutex_unlock(&one);
        g_byte_array_free(b, TRUE);
    }
}

static void mem_cb(unsigned cpu, qemu_plugin_meminfo_t info, uint64_t va, void *ud)
{
    struct qemu_plugin_hwaddr *hw = qemu_plugin_get_hwaddr(info, va);
    if (!hw) {
        return;
    }
    if (qemu_plugin_hwaddr_is_io(hw)) {
        uint64_t io = qemu_plugin_hwaddr_phys_addr(hw);
        if (genet_pa && io >= genet_pa && io < genet_pa + 0x10000 && qemu_plugin_mem_is_store(info) &&
            qemu_plugin_mem_size_shift(info) == 2) {
            g_mutex_lock(&glock);
            genet_store(cpu, (uintptr_t)ud, io - genet_pa, qemu_plugin_mem_get_value(info).data.u32);
            g_mutex_unlock(&glock);
        }
        if (dma_on && (io >> 16) == 0xfec0 && qemu_plugin_mem_is_store(info)) {
            v3d_store(cpu, (uintptr_t)ud, io, qemu_plugin_mem_get_value(info).data.u32);
        }
        return;
    }
    uint64_t pa = qemu_plugin_hwaddr_phys_addr(hw);
    unsigned size = 1u << qemu_plugin_mem_size_shift(info);
    if (pa + size > PA_LIMIT) {
        return;
    }
    /* A page-crossing access continues at an unrelated physical page: only
     * the part inside this 4 KiB page is at pa. */
    if (((pa & 0xfff) + size) > 0x1000) {
        size = 0x1000 - (pa & 0xfff);
    }
    vcpu_t *v = &vc[cpu];
    uint64_t pc = (uintptr_t)ud;
    bool store = qemu_plugin_mem_is_store(info);
    bool cached = v->dcached;
    if (dma_on && cached) {
        unsigned attrs = qemu_plugin_tvpi_attrs(hw);
        cached = (attrs & 0xf0) && ((attrs & 0x0f) > 4 || wc_cached);    /* (normal memory, inner cacheable) */
    }
    for (uint64_t l = pa >> LINE_SHIFT; l <= (pa + size - 1) >> LINE_SHIFT; l++) {
        uint8_t m = wmask(l, pa, size);
        if (genet_pa && dmaown[l] && v->dcached && !store) {
            report(7, cpu, pc, va, pa);
        }
        if (dma_on && cached && devown[l]) {
            if (!store) {
                report(10, cpu, pc, va, pa);
            }
            devown[l] = 0;                                        /* (once for each time a device wrote it) */
        }
        if (cached) {
            bool nc = false;
            for (int k = 0; k < nnc; k++) {
                nc |= pa < nc_hi[k] && pa + size > nc_lo[k];
            }
            if (store && !nc) {
                mark_dirty(l, m, cpu, pc, va);
            }
        } else if (eff_poc(l) & m) {
            report(store ? 3 : 0, cpu, pc, va, pa);
            if (store) {
                pm[l] &= ~m;
                um[l] &= ~m;
            }
        }
    }
}

static void mem_cb_lr(unsigned cpu, qemu_plugin_meminfo_t info, uint64_t va, void *ud)
{
    mem_cb(cpu, info, va, ud);
    struct qemu_plugin_hwaddr *hw = qemu_plugin_get_hwaddr(info, va);
    if (hw && !qemu_plugin_hwaddr_is_io(hw) && qemu_plugin_mem_is_store(info)) {
        uint64_t pa = qemu_plugin_hwaddr_phys_addr(hw);
        if (pa < PA_LIMIT && vc[cpu].dcached) {
            uint64_t l = pa >> LINE_SHIFT, fp = rreg(&vc[cpu], vc[cpu].x[29]), ra[2] = {0, 0};
            GByteArray *b = g_byte_array_new();
            for (int k = 0; k < 2 && fp; k++) {
                g_byte_array_set_size(b, 0);
                if (!qemu_plugin_read_memory_vaddr(fp, b, 16)) {
                    break;
                }
                uint64_t fr[2];
                memcpy(fr, b->data, 16);
                ra[k] = fr[1];
                fp = fr[0];
            }
            g_byte_array_free(b, TRUE);
            wlr[l] = rreg(&vc[cpu], vc[cpu].x[30]);
            wlr2[l] = ra[0];
            wlr3[l] = ra[1];
        }
    }
}

static void dc_cb(unsigned cpu, void *ud)
{
    vcpu_t *v = &vc[cpu];
    const dc_t *d = ud;
    int op = d->op, rt = d->rt;
    uint64_t pc = d->pc;
    uint64_t x = rt == 31 ? 0 : rreg(v, v->x[rt]);
    __atomic_fetch_add(&dcount[op], 1, __ATOMIC_RELAXED);

    if (no_clean && op != DC_ZVA) {
        return;
    }
    if ((op == DC_SW_CLEAN || op == DC_SW_INVAL) && !sw_clean) {
        return;
    }
    if (op == DC_SW_CLEAN || op == DC_SW_INVAL) {
        int level = (x >> 1) & 7;
        if (op == DC_SW_CLEAN) {
            if (level >= 1) {
                poc_ep[cpu] = gepoch;
            } else {
                pou_ep[cpu] = gepoch;
            }
            gepoch++;
        }
        return;
    }
    uint64_t pa;
    if (!qemu_plugin_translate_vaddr(x, &pa)) {
        __atomic_fetch_add(&xlate_fail, 1, __ATOMIC_RELAXED);
        return;
    }
    if (op == DC_ZVA) {
        pa &= ~63ULL;
    }
    if (pa >= PA_LIMIT) {
        return;
    }
    uint64_t l = pa >> LINE_SHIFT;
    if (op == DC_CLEAN || op == DC_CLEAN_POU || op == DC_CLEAN_INVAL) {
        cpc[l] = pc;
    }
    if ((op == DC_CLEAN_INVAL || op == DC_INVAL) && dmaown) {
        dmaown[l] = 0;
    }
    if ((op == DC_CLEAN_INVAL || op == DC_INVAL) && devown) {
        devown[l] = 0;
    }
    switch (op) {
    case DC_CLEAN:
    case DC_CLEAN_INVAL:
        pm[l] = um[l] = 0;
        break;
    case DC_CLEAN_POU:
        um[l] = 0;
        break;
    case DC_INVAL:
        if (eff_poc(l)) {
            report(4, cpu, pc, x, pa);
        }
        pm[l] = um[l] = 0;
        break;
    case DC_ZVA:
        if (v->dcached) {
            if (devown) {
                devown[l] = 0;                                /* (a whole line, written: nothing stale left) */
            }
            mark_dirty(l, 0xff, cpu, pc, x);
        } else {
            if (eff_poc(l)) {
                report(3, cpu, pc, x, pa);
            }
            pm[l] = um[l] = 0;
        }
        break;
    }
}

/* A64 DC <op>, Xt: SYS #op1, C7, CRm, #op2, Xt. */
static int decode_dc(uint32_t i, int *rt)
{
    if ((i & 0xfff8f000) != 0xd5087000) {
        return DC_NONE;
    }
    int op1 = (i >> 16) & 7, crm = (i >> 8) & 0xf, op2 = (i >> 5) & 7;
    *rt = i & 0x1f;
    if (op1 == 3 && op2 == 1) {
        switch (crm) {
        case 14: return DC_CLEAN_INVAL;                       /* CIVAC */
        case 10: case 12: case 13: return DC_CLEAN;           /* CVAC CVAP CVADP */
        case 11: return DC_CLEAN_POU;                         /* CVAU */
        case 4:  return DC_ZVA;
        }
    }
    if (op1 == 0 && op2 == 1 && crm == 6) {
        return DC_INVAL;                                      /* IVAC */
    }
    if (op1 == 0 && op2 == 2) {
        if (crm == 10 || crm == 14) return DC_SW_CLEAN;       /* CSW CISW */
        if (crm == 6) return DC_SW_INVAL;                     /* ISW */
    }
    return DC_NONE;
}

static void tb_trans(struct qemu_plugin_tb *tb)
{
    qemu_plugin_register_vcpu_tb_exec_cb(tb, tb_exec, QEMU_PLUGIN_CB_R_REGS, NULL);

    size_t n = qemu_plugin_tb_n_insns(tb);
    for (size_t k = 0; k < n; k++) {
        struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, k);
        uint64_t pc = qemu_plugin_insn_vaddr(insn);
        bool want_lr = false;
        for (int c = 0; c < ncaller; c++) {
            want_lr |= caller_pc[c] == pc;
        }
        qemu_plugin_register_vcpu_mem_cb(insn, want_lr ? mem_cb_lr : mem_cb,
                                         want_lr ? QEMU_PLUGIN_CB_R_REGS : QEMU_PLUGIN_CB_NO_REGS,
                                         QEMU_PLUGIN_MEM_RW, (void *)(uintptr_t)pc);
        uint32_t enc = 0;
        if (qemu_plugin_insn_data(insn, &enc, sizeof(enc)) == 4) {
            int rt;
            int op = decode_dc(enc, &rt);
            if (op != DC_NONE) {
                dc_t *d = g_new(dc_t, 1);
                d->op = op;
                d->rt = rt;
                d->pc = pc;
                qemu_plugin_register_vcpu_insn_exec_cb(insn, dc_cb,
                                                       QEMU_PLUGIN_CB_R_REGS, d);
            }
        }
    }
}

/* Fetch check, per TB execution, only while instruction caching is off or
 * the line is not at PoU. Kept separate so it can translate in vCPU context. */
typedef struct { uint64_t va, pa; unsigned len; } fetch_t;

static void fetch_cb(unsigned cpu, void *ud)
{
    vcpu_t *v = &vc[cpu];
    const fetch_t *f = ud;
    uint64_t pa = f->pa;
    if (pa >= PA_LIMIT) {
        return;
    }
    uint64_t l = pa >> LINE_SHIFT;
    uint8_t m = wmask(l, pa, f->len);
    if (!v->icached && (eff_poc(l) & m)) {
        report(1, cpu, f->va, f->va, pa);
    } else if (eff_pou(l) & m) {
        report(2, cpu, f->va, f->va, pa);
    }
}

static void tb_trans_all(struct qemu_plugin_tb *tb, void *ud)
{
    tb_trans(tb);
    /* One fetch probe per 64-byte line the TB covers. */
    size_t n = qemu_plugin_tb_n_insns(tb);
    fetch_t *f = NULL;
    for (size_t k = 0; k < n; k++) {
        struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, k);
        uint64_t pc = qemu_plugin_insn_vaddr(insn);
        if (f && (pc >> LINE_SHIFT) == (f->va >> LINE_SHIFT)) {
            f->len = pc + 4 - f->va;
            continue;
        }
        f = g_new(fetch_t, 1);
        f->va = pc;
        f->len = 4;
        /*
         * The physical address now, not when it runs: QEMU keys translated code by physical page and runs it for every
         * process that maps the page, wherever it does; f->va is only the first one's.
         */
        if (!qemu_plugin_translate_vaddr(pc, &f->pa)) {
            f->pa = PA_LIMIT;
        }
        qemu_plugin_register_vcpu_insn_exec_cb(insn, fetch_cb,
                                               QEMU_PLUGIN_CB_NO_REGS, f);
    }
}

static void vcpu_init(unsigned cpu, void *ud)
{
    if (cpu >= MAX_VCPUS) {
        fprintf(stderr, "cachecheck: too many vCPUs\n");
        exit(1);
    }
    vcpu_t *v = &vc[cpu];
    v->buf = g_byte_array_new();
    GArray *r = qemu_plugin_get_registers();
    for (guint i = 0; i < r->len; i++) {
        qemu_plugin_reg_descriptor *d =
            &g_array_index(r, qemu_plugin_reg_descriptor, i);
        int n;
        if (!strcmp(d->name, "cpsr")) {
            v->cpsr = d->handle;
        } else if (sscanf(d->name, "x%d", &n) == 1 && n >= 0 && n < 31 &&
                   d->name[1] >= '0' && d->name[1] <= '9') {
            v->x[n] = d->handle;
        } else if (!strcmp(d->name, "SCTLR_EL1")) {
            v->sctlr[1] = d->handle;
        } else if (!strcmp(d->name, "SCTLR_EL2")) {
            v->sctlr[2] = d->handle;
        } else if (!strcmp(d->name, "SCTLR_EL3")) {
            v->sctlr[3] = d->handle;
        }
    }
    g_array_free(r, TRUE);
    if (!v->cpsr || !v->sctlr[1] || !v->x[0] || !v->x[30]) {
        fprintf(stderr, "cachecheck: missing registers on vCPU %u\n", cpu);
        exit(1);
    }
}

static void at_exit(void *ud)
{
    fprintf(out, "cachecheck summary:");
    for (int k = 0; k < NKINDS; k++) {
        fprintf(out, " %s=%" PRIu64, kname[k], counts[k]);
    }
    fprintf(out, " (unique reports %u)\n", nreports);
    fprintf(out, "dc ops: clean-poc=%" PRIu64 " clean+inval-poc=%" PRIu64 " clean-pou=%" PRIu64 " inval=%" PRIu64
            " zva=%" PRIu64 " sw-clean=%" PRIu64 " sw-inval=%" PRIu64 "\n",
            dcount[DC_CLEAN], dcount[DC_CLEAN_INVAL], dcount[DC_CLEAN_POU], dcount[DC_INVAL],
            dcount[DC_ZVA], dcount[DC_SW_CLEAN], dcount[DC_SW_INVAL]);
    if (dma_on) {
        fprintf(out, "devices: %" PRIu64 " reads of %" PRIu64 " bytes, %" PRIu64 " writes of %" PRIu64 "; the V3D's memory looked at %"
                PRIu64 " times, %" PRIu64 " pages\n", dev_reads, dev_read_bytes, dev_writes, dev_write_bytes, gpu_looks, gpu_pages);
    }
    fprintf(out, "dc by VA that did not translate: %" PRIu64 "\n", xlate_fail);
    fflush(out);
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id,
                                           const qemu_info_t *info,
                                           int argc, char **argv)
{
    out = stderr;
    for (int i = 0; i < argc; i++) {
        if (!strncmp(argv[i], "log=", 4)) {
            out = fopen(argv[i] + 4, "w");
            if (!out) {
                perror(argv[i] + 4);
                return -1;
            }
        } else if (!strncmp(argv[i], "nc=", 3) && nnc < 8) {
            /* nc=<pa>+<len>, e.g. nc=0xd8+0x20 */
            char *e;
            nc_lo[nnc] = strtoull(argv[i] + 3, &e, 0);
            nc_hi[nnc] = nc_lo[nnc] + (*e == '+' ? strtoull(e + 1, NULL, 0) : 8);
            nnc++;
        } else if (!strncmp(argv[i], "caller=", 7) && ncaller < 8) {
            caller_pc[ncaller++] = strtoull(argv[i] + 7, NULL, 0);
        } else if (!strncmp(argv[i], "genet=", 6)) {
            genet_pa = strtoull(argv[i] + 6, NULL, 0);
        } else if (!strcmp(argv[i], "dma=1") || !strcmp(argv[i], "dma=on")) {
            dma_on = true;
        } else if (!strcmp(argv[i], "swclean=0") || !strcmp(argv[i], "swclean=off")) {
            sw_clean = false;
        } else if (!strcmp(argv[i], "noclean=1") || !strcmp(argv[i], "noclean=on")) {
            no_clean = true;
        } else if (!strcmp(argv[i], "wccached=1") || !strcmp(argv[i], "wccached=on")) {
            wc_cached = true;
        } else if (!strncmp(argv[i], "max=", 4)) {
            max_reports = atoi(argv[i] + 4);
        }
    }
    pm = calloc(NLINES, 1);
    um = calloc(NLINES, 1);
    hold = calloc(NLINES, 1);
    ep = calloc(NLINES, sizeof(*ep));
    wpc = calloc(NLINES, sizeof(*wpc));
    wva = calloc(NLINES, sizeof(*wva));
    cpc = calloc(NLINES, sizeof(*cpc));
    wlr = calloc(NLINES, sizeof(*wlr));
    wlr2 = calloc(NLINES, sizeof(*wlr2));
    wlr3 = calloc(NLINES, sizeof(*wlr3));
    dmaown = calloc(NLINES, 1);
    if (!pm || !um || !hold || !ep || !wpc || !wva || !dmaown) {
        return -1;
    }
    if (dma_on) {
        devown = calloc(NLINES, 1);
        if (!devown) {
            return -1;
        }
        qemu_plugin_tvpi_dma(dma_hook);
    }
    seen = g_hash_table_new(g_direct_hash, g_direct_equal);
    g_mutex_init(&lock);
    qemu_plugin_register_vcpu_init_cb(id, vcpu_init, NULL);
    qemu_plugin_register_vcpu_tb_trans_cb(id, tb_trans_all, NULL);
    qemu_plugin_register_atexit_cb(id, at_exit, NULL);
    return 0;
}
