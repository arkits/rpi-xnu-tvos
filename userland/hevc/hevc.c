/* hevc.h's functions: the stream's headers (H.265, 7.3), the references (8.3), and the hardware's command list. */
#include "hevc.h"
#include "registers.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* (functions: a macro would read the stream twice in MIN(ue(b), 5)) */
static inline int64_t MIN(int64_t a, int64_t b) { return a < b ? a : b; }
static inline int64_t MAX(int64_t a, int64_t b) { return a > b ? a : b; }

/* ---- Bits ---- */

enum { HEADER_BYTES = 8192 };           /* no parameter set or slice header is longer than that in any film */

struct bits {
	uint8_t bytes[HEADER_BYTES + 8];        /* without the emulation prevention bytes */
	size_t size, at;                        /* bytes; bits */
	uint16_t escape[HEADER_BYTES / 2];      /* before which byte of these one was taken out */
	unsigned escapes;
	bool over;                              /* read past the end */
};

static void
bits_of(struct bits * b, const uint8_t * p, size_t n)
{
	unsigned zeroes = 0;

	b->size = b->at = b->escapes = 0;
	b->over = false;
	for (size_t i = 0; i < n && b->size < HEADER_BYTES; i++) {
		if (zeroes >= 2 && p[i] == 3) {
			b->escape[b->escapes++] = (uint16_t) b->size;
			zeroes = 0;
			continue;
		}
		zeroes = p[i] == 0 ? zeroes + 1 : 0;
		b->bytes[b->size++] = p[i];
	}
	memset(b->bytes + b->size, 0, 8);
}

static uint32_t
u(struct bits * b, unsigned n)
{
	uint64_t v = 0;

	if (n == 0) {
		return 0;
	}
	if (b->at + n > b->size * 8) {
		b->over = true;
		return 0;
	}
	for (unsigned i = 0; i < 5; i++) {
		v = v << 8 | b->bytes[b->at / 8 + i];
	}
	v = v >> (40 - n - b->at % 8) & ((1ULL << n) - 1);
	b->at += n;
	return (uint32_t) v;
}

static uint32_t
ue(struct bits * b)
{
	unsigned zeroes = 0;

	while (!b->over && u(b, 1) == 0) {
		if (++zeroes == 32) {
			b->over = true;
		}
	}
	return b->over ? 0 : (1U << zeroes) - 1 + u(b, zeroes);
}

static int32_t
se(struct bits * b)
{
	uint32_t v = ue(b);

	return v & 1 ? (int32_t) (v / 2 + 1) : -(int32_t) (v / 2);
}

static enum hevc_result
bad(struct hevc * h, enum hevc_result r, const char * format, ...)
{
	va_list ap;

	va_start(ap, format);
	vsnprintf(h->why, sizeof(h->why), format, ap);
	va_end(ap);
	return r;
}

/* ---- Scaling lists ---- */

/* Table 7-6, along the diagonals */
static const uint8_t default_intra[64] = {
	16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 17, 16, 17, 16, 17, 18, 17, 18, 18, 17, 18, 21, 19, 20, 21, 20, 19, 21, 24, 22, 22, 24,
	24, 22, 22, 24, 25, 25, 27, 30, 27, 25, 25, 29, 31, 35, 35, 31, 29, 36, 41, 44, 41, 36, 47, 54, 54, 47, 65, 70, 65, 88, 88, 115,
}, default_inter[64] = {
	16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 17, 17, 17, 17, 17, 18, 18, 18, 18, 18, 18, 20, 20, 20, 20, 20, 20, 20, 24, 24, 24, 24,
	24, 24, 24, 24, 25, 25, 25, 25, 25, 25, 25, 28, 28, 28, 28, 28, 28, 33, 33, 33, 33, 33, 41, 41, 41, 41, 54, 54, 54, 71, 71, 91,
};

/* where the N'th coefficient of a SIDE x SIDE block is, going up along its diagonals */
static void
diagonal(unsigned side, uint8_t order[64])
{
	unsigned n = 0;

	for (unsigned d = 0; d < 2 * side - 1; d++) {
		for (unsigned x = 0; x <= d; x++) {
			if (x < side && d - x < side) {
				order[n++] = (uint8_t) ((d - x) * side + x);
			}
		}
	}
}

static void
scaling_default(struct hevc_scaling * s, unsigned size, unsigned matrix)
{
	uint8_t order[64];

	if (size == 0) {
		memset(s->small[matrix], 16, 16);
		return;
	}
	diagonal(8, order);
	for (unsigned i = 0; i < 64; i++) {
		s->list[size - 1][matrix][order[i]] = (matrix < 3 ? default_intra : default_inter)[i];
	}
	if (size > 1) {
		s->dc[size - 2][matrix] = 16;
	}
}

static void
scaling_defaults(struct hevc_scaling * s)
{
	for (unsigned size = 0; size < 4; size++) {
		for (unsigned matrix = 0; matrix < 6; matrix++) {
			scaling_default(s, size, matrix);
		}
	}
}

static bool
scaling_lists(struct bits * b, struct hevc_scaling * s)
{
	scaling_defaults(s);
	for (unsigned size = 0; size < 4; size++) {
		const unsigned step = size == 3 ? 3 : 1, count = size == 0 ? 16 : 64;
		uint8_t order[64];

		diagonal(size == 0 ? 4 : 8, order);
		for (unsigned matrix = 0; matrix < 6; matrix += step) {
			uint8_t * to = size == 0 ? s->small[matrix] : s->list[size - 1][matrix];

			if (u(b, 1) == 0) {
				const uint32_t back = ue(b) * step;

				if (back > matrix) {
					return false;
				} else if (back == 0) {
					scaling_default(s, size, matrix);
				} else {
					memcpy(to, size == 0 ? s->small[matrix - back] : s->list[size - 1][matrix - back], count);
					if (size > 1) {
						s->dc[size - 2][matrix] = s->dc[size - 2][matrix - back];
					}
				}
			} else {
				int32_t next = 8;

				if (size > 1) {
					next = se(b) + 8;
					s->dc[size - 2][matrix] = (uint8_t) next;
				}
				for (unsigned i = 0; i < count; i++) {
					next = (next + se(b) + 256) & 255;
					to[order[i]] = (uint8_t) next;
				}
			}
		}
	}
	return !b->over;
}

/* ---- Parameter sets ---- */

static bool
reference_set(struct bits * b, struct hevc_set * sets, unsigned at, unsigned count, struct hevc_set * s)
{
	memset(s, 0, sizeof(*s));
	if (at != 0 && u(b, 1)) {
		/* from another one: each of its pictures, and the one it was for, moved by DELTA, or left out */
		const unsigned back = at == count ? ue(b) + 1 : 1;
		const int32_t sign = u(b, 1) ? -1 : 1, delta = sign * (int32_t) (ue(b) + 1);
		const struct hevc_set * r;
		bool used[17], kept[17];
		unsigned n;

		if (back > at || b->over) {
			return false;
		}
		r = &sets[at - back];
		n = r->before + r->after;
		for (unsigned i = 0; i <= n; i++) {
			used[i] = u(b, 1);
			kept[i] = used[i] || u(b, 1);
		}
		/* those before it, nearest first; then those after it, nearest first. (r's are in that order themselves) */
		n = 0;
#define TAKE(i, d) do { \
			if (n == 16) { return false; } \
			s->delta[n] = (d); s->used[n++] = used[i]; \
		} while (0)
		for (int i = r->after - 1; i >= 0; i--) {
			const int32_t d = r->delta[r->before + i] + delta;

			if (d < 0 && kept[r->before + i]) {
				TAKE(r->before + i, d);
			}
		}
		if (delta < 0 && kept[r->before + r->after]) {
			TAKE(r->before + r->after, delta);
		}
		for (unsigned i = 0; i < r->before; i++) {
			const int32_t d = r->delta[i] + delta;

			if (d < 0 && kept[i]) {
				TAKE(i, d);
			}
		}
		s->before = (uint8_t) n;
		for (int i = r->before - 1; i >= 0; i--) {
			const int32_t d = r->delta[i] + delta;

			if (d > 0 && kept[i]) {
				TAKE(i, d);
			}
		}
		if (delta > 0 && kept[r->before + r->after]) {
			TAKE(r->before + r->after, delta);
		}
		for (unsigned i = 0; i < r->after; i++) {
			const int32_t d = r->delta[r->before + i] + delta;

			if (d > 0 && kept[r->before + i]) {
				TAKE(r->before + i, d);
			}
		}
#undef TAKE
		s->after = (uint8_t) (n - s->before);
	} else {
		const uint32_t before = ue(b), after = ue(b);
		int32_t poc = 0;

		if (before > 16 || after > 16 - before) {
			return false;
		}
		s->before = (uint8_t) before;
		s->after = (uint8_t) after;
		for (unsigned i = 0; i < before + after; i++) {
			if (i == before) {
				poc = 0;
			}
			poc += (i < before ? -1 : 1) * (int32_t) (ue(b) + 1);
			s->delta[i] = poc;
			s->used[i] = u(b, 1);
		}
	}
	return !b->over;
}

static enum hevc_result
sps_of(struct hevc * h, struct bits * b)
{
	struct hevc_sps s = { 0 };
	uint32_t id, chroma, conformance;
	bool present[8], level[8];

	(void) u(b, 4);
	s.layers = (uint8_t) (u(b, 3) + 1);
	(void) u(b, 1);
	(void) u(b, 3);                         /* profile space, tier */
	s.profile = (uint8_t) u(b, 5);
	(void) u(b, 32);                        /* compatibility */
	(void) u(b, 32), (void) u(b, 16);       /* constraints, level */
	(void) u(b, 8);
	if (s.layers > 7) {
		return bad(h, HEVC_BAD, "SPS: %u layers", s.layers);
	}
	for (unsigned i = 0; i + 1 < s.layers; i++) {
		present[i] = u(b, 1);
		level[i] = u(b, 1);
	}
	for (unsigned i = s.layers - 1; i > 0 && i < 8 && s.layers > 1; i++) {
		(void) u(b, 2);
	}
	for (unsigned i = 0; i + 1 < s.layers; i++) {
		if (present[i]) {
			(void) u(b, 32), (void) u(b, 32), (void) u(b, 24);
		}
		if (level[i]) {
			(void) u(b, 8);
		}
	}
	id = ue(b);
	chroma = ue(b);
	if (id > 15) {
		return bad(h, HEVC_BAD, "SPS %u", id);
	}
	if (chroma == 3) {
		(void) u(b, 1);
	}
	s.width = ue(b);
	s.height = ue(b);
	conformance = u(b, 1);
	if (conformance) {
		const uint32_t sx = chroma == 1 || chroma == 2 ? 2 : 1, sy = chroma == 1 ? 2 : 1;

		s.left = ue(b) * sx;
		s.right = ue(b) * sx;
		s.top = ue(b) * sy;
		s.bottom = ue(b) * sy;
	}
	s.bits = (uint8_t) (ue(b) + 8);
	s.chroma = chroma == 1 && ue(b) + 8 == s.bits;
	if (!s.chroma) {
		s.valid = true;                 /* (nothing the hardware has: hevc_supported()) */
		h->sps[id] = s;
		return HEVC_OK;
	}
	s.log2_poc = (uint8_t) (ue(b) + 4);
	for (unsigned i = u(b, 1) ? 0 : s.layers - 1; i < s.layers; i++) {
		s.pictures = (uint8_t) (ue(b) + 1);     /* (the last one counts) */
		(void) ue(b), (void) ue(b);
	}
	s.log2_block = (uint8_t) (ue(b) + 3);
	s.log2_ctb = (uint8_t) (s.log2_block + ue(b));
	s.log2_transform = (uint8_t) (ue(b) + 2);
	s.log2_transform_most = (uint8_t) (s.log2_transform + ue(b));
	s.depth_inter = (uint8_t) ue(b);
	s.depth_intra = (uint8_t) ue(b);
	s.scaling = u(b, 1);
	if (s.scaling) {
		if (!u(b, 1)) {
			scaling_defaults(&s.lists);
		} else if (!scaling_lists(b, &s.lists)) {
			return bad(h, HEVC_BAD, "SPS: scaling lists");
		}
	}
	s.amp = u(b, 1);
	s.sao = u(b, 1);
	s.pcm = u(b, 1);
	if (s.pcm) {
		s.pcm_bits = (uint8_t) (u(b, 4) + 1);
		s.pcm_bits_chroma = (uint8_t) (u(b, 4) + 1);
		s.log2_pcm = (uint8_t) (ue(b) + 3);
		s.log2_pcm_most = (uint8_t) (s.log2_pcm + ue(b));
		s.pcm_unfiltered = u(b, 1);
	}
	{
		const uint32_t sets = ue(b);

		if (sets > 64) {
			return bad(h, HEVC_BAD, "SPS: %u reference picture sets", sets);
		}
		s.sets = (uint8_t) sets;
		for (unsigned i = 0; i < sets; i++) {
			if (!reference_set(b, s.set, i, sets, &s.set[i])) {
				return bad(h, HEVC_BAD, "SPS: reference picture set %u", i);
			}
		}
	}
	s.long_term = u(b, 1);
	if (s.long_term) {
		const uint32_t n = ue(b);

		if (n > 32) {
			return bad(h, HEVC_BAD, "SPS: %u long-term pictures", n);
		}
		s.long_terms = (uint8_t) n;
		for (unsigned i = 0; i < n; i++) {
			s.long_term_poc[i] = u(b, s.log2_poc);
			s.long_term_used[i] = u(b, 1);
		}
	}
	s.temporal_motion = u(b, 1);
	s.strong_intra = u(b, 1);
	/* (VUI: colours and timing, which the container says too; extensions: none in the profiles the hardware has) */
	if (b->over || s.log2_poc > 16 || s.log2_block > 6 || s.log2_ctb < 4 || s.log2_ctb > 6 || s.log2_transform > 5 ||
	    s.log2_transform >= s.log2_block || s.log2_transform_most > MIN(s.log2_ctb, 5) || s.width == 0 || s.height == 0 ||
	    s.width > 16384 || s.height > 16384 || s.width % (1U << s.log2_block) != 0 || s.height % (1U << s.log2_block) != 0 ||
	    s.left + s.right >= s.width || s.top + s.bottom >= s.height || s.pictures > 16 || s.depth_inter > 4 || s.depth_intra > 4 ||
	    (s.pcm && (s.log2_pcm_most > MIN(s.log2_ctb, 5) || s.pcm_bits > s.bits || s.pcm_bits_chroma > s.bits))) {
		return bad(h, HEVC_BAD, "SPS: %ux%u, blocks of %u to %u, %u pictures: no such stream", s.width, s.height, 1U << (s.log2_block & 31),
		    1U << (s.log2_ctb & 31), s.pictures);
	}
	s.across = (s.width + (1U << s.log2_ctb) - 1) >> s.log2_ctb;
	s.down = (s.height + (1U << s.log2_ctb) - 1) >> s.log2_ctb;
	s.valid = true;
	h->sps[id] = s;
	return HEVC_OK;
}

static enum hevc_result
pps_of(struct hevc * h, struct bits * b)
{
	struct hevc_pps p = { 0 };
	const uint32_t id = ue(b), sps = ue(b);
	uint32_t v;

	if (id > 63 || sps > 15) {
		return bad(h, HEVC_BAD, "PPS %u of SPS %u", id, sps);
	}
	p.sps = (uint8_t) sps;
	p.dependent = u(b, 1);
	p.output_flag = u(b, 1);
	p.extra_bits = (uint8_t) u(b, 3);
	p.sign_hiding = u(b, 1);
	p.cabac_init = u(b, 1);
	for (unsigned i = 0; i < 2; i++) {
		v = ue(b) + 1;
		p.active[i] = (uint8_t) MIN(v, 17);
	}
	p.qp = (int8_t) (26 + se(b));
	p.constrained_intra = u(b, 1);
	p.transform_skip = u(b, 1);
	p.qp_delta = u(b, 1);
	p.qp_depth = p.qp_delta ? (uint8_t) ue(b) : 0;
	p.cb = (int8_t) se(b);
	p.cr = (int8_t) se(b);
	p.slice_chroma_qp = u(b, 1);
	p.weighted = u(b, 1);
	p.weighted_both = u(b, 1);
	p.transquant_bypass = u(b, 1);
	p.tiles = u(b, 1);
	p.wavefront = u(b, 1);
	p.tiles_across = p.tiles_down = 1;
	p.across_tiles = true;
	p.uniform = true;
	if (p.tiles) {
		const uint32_t across = ue(b) + 1, down = ue(b) + 1;

		if (across > 20 || down > 22) {
			return bad(h, HEVC_BAD, "PPS: %u x %u tiles", across, down);
		}
		p.tiles_across = (uint8_t) across;
		p.tiles_down = (uint8_t) down;
		p.uniform = u(b, 1);
		if (!p.uniform) {
			for (unsigned i = 0; i + 1 < across; i++) {
				p.wide[i] = (uint16_t) (ue(b) + 1);
			}
			for (unsigned i = 0; i + 1 < down; i++) {
				p.high[i] = (uint16_t) (ue(b) + 1);
			}
		}
		p.across_tiles = u(b, 1);
	}
	p.across_slices = u(b, 1);
	if (u(b, 1)) {
		p.deblocking_override = u(b, 1);
		p.deblocking_off = u(b, 1);
		if (!p.deblocking_off) {
			p.beta = (int8_t) se(b);
			p.tc = (int8_t) se(b);
		}
	}
	p.scaling = u(b, 1);
	if (p.scaling && !scaling_lists(b, &p.lists)) {
		return bad(h, HEVC_BAD, "PPS: scaling lists");
	}
	p.list_modification = u(b, 1);
	p.log2_merge = (uint8_t) (ue(b) + 2);
	p.header_extension = u(b, 1);
	if (b->over || p.active[0] > 16 || p.active[1] > 16 || p.qp_depth > 3 || p.log2_merge > 6 || p.beta < -6 || p.beta > 6 ||
	    p.tc < -6 || p.tc > 6 || p.cb < -12 || p.cb > 12 || p.cr < -12 || p.cr > 12) {
		return bad(h, HEVC_BAD, "PPS %u: no such stream", id);
	}
	p.valid = true;
	h->pps[id] = p;
	return HEVC_OK;
}

enum hevc_result
hevc_parameters(struct hevc * h, const uint8_t * nal, size_t n)
{
	struct bits * b;
	enum hevc_result r = HEVC_OK;
	const unsigned type = n > 2 ? nal[0] >> 1 & 63 : 0;

	if (type != 33 && type != 34) {
		/* (hvcC may have messages in it as well) */
		return type == 32 || type == 39 || type == 40 ? HEVC_OK : bad(h, HEVC_BAD, "NAL of type %u is no parameter set", type);
	}
	if ((b = malloc(sizeof(*b))) == NULL) {
		return bad(h, HEVC_BAD, "no memory");
	}
	bits_of(b, nal + 2, n - 2);
	r = type == 33 ? sps_of(h, b) : pps_of(h, b);
	free(b);
	return r;
}

bool
hevc_supported(struct hevc * h, const struct hevc_sps * s)
{
	if (!s->chroma || (s->bits != 8 && s->bits != 10)) {
		(void) bad(h, HEVC_UNSUPPORTED, "not 4:2:0 of 8 or 10 bits");
	} else if (s->width > HEVC_WIDEST || s->height > HEVC_WIDEST || s->width < 16 || s->height < 16) {
		(void) bad(h, HEVC_UNSUPPORTED, "%ux%u", s->width, s->height);
	} else if (s->profile > 3) {
		(void) bad(h, HEVC_UNSUPPORTED, "profile %u", s->profile);
	} else {
		return true;
	}
	return false;
}

/* ---- Slices ---- */

enum { SLICE_B = 0, SLICE_P = 1, SLICE_I = 2 };

struct weight { int32_t luma, luma_offset, chroma[2], chroma_offset[2]; };

struct slice {
	bool first, dependent, sao[2], motion, mvd_l1_zero, cabac_init, collocated_l0, deblocking_off, across;
	uint8_t type, pps, active[2], merge, collocated;
	uint32_t address, poc_low;
	int32_t qp, cb, cr, beta, tc;
	uint8_t set_total;              /* pictures this one may refer to */
	bool modified[2];
	uint8_t entry[2][16];
	bool weighted;
	uint8_t denominator, chroma_denominator;
	struct weight weight[2][16];
	struct hevc_set set;
	uint8_t long_terms;
	int32_t long_term_poc[33];
	bool long_term_full[33], long_term_used[33];
	size_t data;                    /* where its arithmetic code begins, from the NAL's first byte */
	/* the lists, as the hardware's slots */
	uint8_t list[2][16];
};

static unsigned
bits_for(uint32_t count)                /* to say a number under COUNT */
{
	unsigned n = 0;

	while (n < 32 && (1ULL << n) < count) {
		n++;
	}
	return n;
}

static enum hevc_result
slice_header(struct hevc * h, struct bits * b, unsigned type, struct slice * s)
{
	const bool random = type >= 16 && type <= 23, idr = type == 19 || type == 20;
	const struct hevc_pps * p;
	const struct hevc_sps * q;
	const bool first = u(b, 1);
	uint32_t address = 0, id;
	bool dependent = false;

	if (random) {
		(void) u(b, 1);
	}
	id = ue(b);
	if (id > 63 || !h->pps[id].valid || !h->sps[h->pps[id].sps].valid) {
		return bad(h, HEVC_BAD, "a slice with PPS %u, which never came", id);
	}
	p = &h->pps[id];
	q = &h->sps[p->sps];
	if (!hevc_supported(h, q)) {
		return HEVC_UNSUPPORTED;
	}
	if (!first) {
		dependent = p->dependent && u(b, 1);
		address = u(b, bits_for(q->across * q->down));
		if (address == 0 || address >= q->across * q->down) {
			return bad(h, HEVC_BAD, "a slice at block %u", address);
		}
	}
	if (dependent && !s->type && s->data == 0) {
		return bad(h, HEVC_BAD, "a dependent slice without one before");
	}
	if (!dependent) {
		memset(s, 0, sizeof(*s));
	}
	s->first = first;
	s->dependent = dependent;
	s->address = address;
	s->pps = (uint8_t) id;
	if (!dependent) {
		uint32_t t;

		(void) u(b, p->extra_bits);
		t = ue(b);
		if (t > 2 || (random && type != 21 && t != SLICE_I)) {
			return bad(h, HEVC_BAD, "a slice of type %u", t);
		}
		s->type = (uint8_t) t;
		if (p->output_flag) {
			(void) u(b, 1);
		}
		if (!idr) {
			s->poc_low = u(b, q->log2_poc);
			if (!u(b, 1)) {
				if (!reference_set(b, (struct hevc_set *) (uintptr_t) q->set, q->sets, q->sets, &s->set)) {
					return bad(h, HEVC_BAD, "a slice's reference picture set");
				}
			} else {
				const uint32_t at = u(b, bits_for(q->sets));

				if (at >= q->sets) {
					return bad(h, HEVC_BAD, "a slice with reference picture set %u", at);
				}
				s->set = q->set[at];
			}
			if (q->long_term) {
				const uint32_t listed = q->long_terms ? ue(b) : 0, own = ue(b);
				uint32_t cycles = 0;

				if (listed + own > 32 || listed > 32) {
					return bad(h, HEVC_BAD, "a slice with %u long-term pictures", listed + own);
				}
				s->long_terms = (uint8_t) (listed + own);
				for (unsigned i = 0; i < listed + own; i++) {
					uint32_t low;

					if (i < listed) {
						const uint32_t at = u(b, bits_for(q->long_terms));

						if (at >= q->long_terms) {
							return bad(h, HEVC_BAD, "a slice with long-term picture %u", at);
						}
						low = q->long_term_poc[at];
						s->long_term_used[i] = q->long_term_used[at];
					} else {
						low = u(b, q->log2_poc);
						s->long_term_used[i] = u(b, 1);
					}
					s->long_term_poc[i] = (int32_t) low;
					s->long_term_full[i] = u(b, 1);
					if (i == 0 || i == listed) {
						cycles = 0;
					}
					if (s->long_term_full[i]) {
						cycles += ue(b);
						/* (relative to this picture: made whole in references(), where its POC is known) */
						s->long_term_poc[i] -= (int32_t) (cycles << q->log2_poc);
					}
				}
			}
			if (q->temporal_motion) {
				s->motion = u(b, 1);
			}
		}
		for (unsigned i = 0; i < s->set.before + s->set.after; i++) {
			s->set_total += s->set.used[i];
		}
		for (unsigned i = 0; i < s->long_terms; i++) {
			s->set_total += s->long_term_used[i];
		}
		if (q->sao) {
			s->sao[0] = u(b, 1);
			s->sao[1] = u(b, 1);
		}
		s->collocated_l0 = true;
		if (s->type != SLICE_I) {
			const unsigned lists = s->type == SLICE_B ? 2 : 1;

			s->active[0] = p->active[0];
			s->active[1] = lists == 2 ? p->active[1] : 0;
			if (u(b, 1)) {
				for (unsigned l = 0; l < lists; l++) {
					const uint32_t n = ue(b) + 1;

					s->active[l] = (uint8_t) MIN(n, 17);
				}
			}
			if (s->active[0] > 16 || s->active[1] > 16 || s->set_total == 0 || s->set_total > 16) {
				return bad(h, HEVC_BAD, "a slice with %u and %u references of %u", s->active[0], s->active[1], s->set_total);
			}
			if (p->list_modification && s->set_total > 1) {
				for (unsigned l = 0; l < lists; l++) {
					s->modified[l] = u(b, 1);
					for (unsigned i = 0; s->modified[l] && i < s->active[l]; i++) {
						s->entry[l][i] = (uint8_t) u(b, bits_for(s->set_total));
						if (s->entry[l][i] >= s->set_total) {
							return bad(h, HEVC_BAD, "a slice's list names reference %u of %u", s->entry[l][i], s->set_total);
						}
					}
				}
			}
			if (lists == 2) {
				s->mvd_l1_zero = u(b, 1);
			}
			if (p->cabac_init) {
				s->cabac_init = u(b, 1);
			}
			if (s->motion) {
				if (lists == 2) {
					s->collocated_l0 = u(b, 1);
				}
				if (s->active[s->collocated_l0 ? 0 : 1] > 1) {
					const uint32_t c = ue(b);

					if (c >= s->active[s->collocated_l0 ? 0 : 1]) {
						return bad(h, HEVC_BAD, "a slice with collocated picture %u", c);
					}
					s->collocated = (uint8_t) c;
				}
			}
			s->weighted = s->type == SLICE_P ? p->weighted : p->weighted_both;
			if (s->weighted) {
				const uint32_t luma = ue(b);
				const int32_t chroma = (int32_t) luma + se(b);

				if (luma > 7 || chroma < 0 || chroma > 7) {
					return bad(h, HEVC_BAD, "a slice's weights are in %u and %d bits", luma, chroma);
				}
				s->denominator = (uint8_t) luma;
				s->chroma_denominator = (uint8_t) chroma;
				for (unsigned l = 0; l < lists; l++) {
					bool has[2][16];

					for (unsigned k = 0; k < 2; k++) {
						for (unsigned i = 0; i < s->active[l]; i++) {
							has[k][i] = u(b, 1);
						}
					}
					for (unsigned i = 0; i < s->active[l]; i++) {
						struct weight * w = &s->weight[l][i];

						w->luma = 1 << luma;
						w->chroma[0] = w->chroma[1] = 1 << chroma;
						if (has[0][i]) {
							w->luma += se(b);
							w->luma_offset = se(b);
						}
						for (unsigned c = 0; has[1][i] && c < 2; c++) {
							int32_t o;

							w->chroma[c] += se(b);
							o = 128 + se(b) - (128 * w->chroma[c] >> chroma);
							w->chroma_offset[c] = MAX(-128, MIN(127, o));
						}
					}
				}
			}
			s->merge = (uint8_t) (5 - MIN(ue(b), 5));
			if (s->merge == 0) {
				return bad(h, HEVC_BAD, "a slice without merge candidates");
			}
		}
		s->qp = p->qp + se(b);
		if (p->slice_chroma_qp) {
			s->cb = se(b);
			s->cr = se(b);
		}
		s->deblocking_off = p->deblocking_off;
		s->beta = p->beta;
		s->tc = p->tc;
		if (p->deblocking_override && u(b, 1)) {
			s->deblocking_off = u(b, 1);
			if (!s->deblocking_off) {
				s->beta = se(b);
				s->tc = se(b);
			}
		}
		s->across = p->across_slices;
		if (p->across_slices && (s->sao[0] || s->sao[1] || !s->deblocking_off)) {
			s->across = u(b, 1);
		}
		if (s->qp < -6 * (q->bits - 8) || s->qp > 51 || s->beta < -6 || s->beta > 6 || s->tc < -6 || s->tc > 6 || s->cb < -12 ||
		    s->cb > 12 || s->cr < -12 || s->cr > 12) {
			return bad(h, HEVC_BAD, "a slice with QP %d", s->qp);
		}
	}
	if (p->tiles || p->wavefront) {
		/* where the tiles or rows begin in the data, which the hardware finds by itself */
		const uint32_t n = ue(b), bits = n ? ue(b) + 1 : 0;

		if (n > 440 || bits > 32) {
			return bad(h, HEVC_BAD, "a slice with %u entry points", n);
		}
		for (unsigned i = 0; i < n; i++) {
			(void) u(b, bits);
		}
	}
	if (p->header_extension) {
		const uint32_t n = ue(b);

		if (n > 256) {
			return bad(h, HEVC_BAD, "a slice header's extension of %u bytes", n);
		}
		for (unsigned i = 0; i < n; i++) {
			(void) u(b, 8);
		}
	}
	if (u(b, 1) != 1 || b->over) {
		return bad(h, HEVC_BAD, "a slice header without its end");
	}
	b->at = (b->at + 7) & ~(size_t) 7;
	s->data = 2 + b->at / 8;
	for (unsigned i = 0; i < b->escapes && b->escape[i] <= b->at / 8; i++) {
		s->data++;
	}
	return HEVC_OK;
}

/* ---- References ---- */

void
hevc_forget(struct hevc * h)
{
	memset(h->frame, 0, sizeof(h->frame));
	h->begun = false;
}

/* The slots' pictures in the order the lists begin with: before, after, long-term (8.3.2) */
struct candidates {
	unsigned count;
	uint8_t slot[16];               /* of the hardware */
	uint8_t frame[16];              /* HEVC_NO_FRAME: it never came */
	int32_t poc[16];
	bool long_term[16];
};

static unsigned
frame_find(const struct hevc * h, int32_t poc, uint32_t mask)
{
	for (unsigned i = 0; i < HEVC_FRAMES; i++) {
		if (h->frame[i].held && (((uint32_t) h->frame[i].poc ^ (uint32_t) poc) & mask) == 0) {
			return i;
		}
	}
	return HEVC_NO_FRAME;
}

static void
references(struct hevc * h, const struct slice * s, int32_t poc, struct candidates * c)
{
	bool keep[HEVC_FRAMES] = { false }, lasting[HEVC_FRAMES] = { false };
	const uint32_t low = (1U << h->active->log2_poc) - 1;

	memset(c, 0, sizeof(*c));
#define CANDIDATE(f, p, l) do { \
		if (c->count < 16) { \
			c->frame[c->count] = (uint8_t) (f); c->poc[c->count] = (p); c->long_term[c->count] = (l); \
			c->slot[c->count] = (uint8_t) c->count; c->count++; \
		} \
	} while (0)
	for (unsigned i = 0; i < s->set.before + s->set.after; i++) {
		const int32_t p = poc + s->set.delta[i];
		const unsigned f = frame_find(h, p, ~0U);

		if (f != HEVC_NO_FRAME) {
			keep[f] = true;
		}
		if (s->set.used[i]) {
			CANDIDATE(f, p, false);
		}
	}
	for (unsigned i = 0; i < s->long_terms; i++) {
		int32_t p = s->long_term_poc[i];
		unsigned f;

		if (s->long_term_full[i]) {
			p += poc - (int32_t) ((uint32_t) poc & low);
		}
		f = frame_find(h, p, s->long_term_full[i] ? ~0U : low);
		if (f != HEVC_NO_FRAME) {
			keep[f] = lasting[f] = true;
			p = h->frame[f].poc;
		}
		if (s->long_term_used[i]) {
			CANDIDATE(f, p, true);
		}
	}
#undef CANDIDATE
	for (unsigned i = 0; i < HEVC_FRAMES; i++) {
		h->frame[i].held = h->frame[i].held && keep[i];
		h->frame[i].long_term = lasting[i];
	}
}

/* A slice's two lists (8.3.4): the candidates over and over, list 1 with the later ones first; or as the slice says */
static void
lists(struct slice * s, const struct candidates * c)
{
	unsigned before = 0, after = 0;

	for (unsigned i = 0; i < s->set.before + s->set.after; i++) {
		*(i < s->set.before ? &before : &after) += s->set.used[i];
	}
	for (unsigned l = 0; l < 2; l++) {
		for (unsigned i = 0; i < s->active[l]; i++) {
			unsigned at = s->modified[l] ? s->entry[l][i] : i % c->count;

			if (l == 1 && at < before + after) {
				at = at < after ? before + at : at - after;
			}
			s->list[l][i] = (uint8_t) at;
		}
	}
}

/* ---- The hardware's list ---- */

struct writer {
	struct hevc_job * job;
	bool full;
	/* the tile (or row) being decoded: where it begins, and what its beginning was told */
	uint32_t tile_x, tile_y, x, y, slice_word;
	int32_t qp;
};

struct picture {
	const struct hevc_sps * sps;
	const struct hevc_pps * pps;
	uint32_t column[21], line[23];  /* where tiles begin, in blocks; then the picture's end */
	uint32_t start;                 /* H_SLICESTART: of the last slice that is not dependent */
};

static void
put(struct writer * w, uint32_t address, uint32_t data)
{
	struct hevc_job * j = w->job;

	if (j->count == j->room) {
		const uint32_t room = j->room ? j->room * 2 : 8192;
		struct hevc_command * more = room <= 1U << 20 ? realloc(j->commands, room * sizeof(*more)) : NULL;

		if (more == NULL) {
			w->full = true;
			return;
		}
		j->commands = more;
		j->room = room;
	}
	j->commands[j->count++] = (struct hevc_command) { address, data };
}

/*
 * What the arithmetic decoder's 154 contexts begin with (tables 9-5 to 9-37), in the hardware's order; for slices that are
 * intra, and for the two kinds the others choose from.
 */
#define COEFF_LAST(...) __VA_ARGS__, __VA_ARGS__        /* (x, then y) */
static const uint8_t contexts[3][H_CONTEXT_COUNT] = {
	{
		/* SAO merge, type; split; skip; bypass; prediction mode; partitions; intra luma, chroma */
		153, 200, 139, 141, 157, 154, 154, 154, 154, 154, 184, 154, 154, 154, 184, 63,
		/* merge flag, index; inter direction; reference index; predictor; vector difference; residual */
		154, 154, 154, 154, 154, 154, 154, 154, 154, 154, 154, 154, 154,
		/* split transform; coded luma, chroma; QP difference */
		153, 138, 138, 111, 141, 94, 138, 182, 154, 154, 154,
		/* greater than one */
		140, 92, 137, 138, 140, 152, 138, 139, 153, 74, 149, 92, 139, 107, 122, 152, 140, 179, 166, 182, 140, 227, 122, 197,
		COEFF_LAST(110, 110, 124, 125, 140, 153, 125, 127, 140, 109, 111, 143, 127, 111, 79, 108, 123, 63),
		/* coded sub-block; greater than two; transform skip */
		91, 171, 134, 141, 138, 153, 136, 167, 152, 152, 139, 139,
		/* significant */
		111, 111, 125, 110, 110, 94, 124, 108, 124, 107, 125, 141, 179, 153, 125, 107, 125, 141, 179, 153, 125,
		107, 125, 141, 179, 153, 125, 140, 139, 182, 182, 152, 136, 152, 136, 153, 136, 139, 111, 136, 139, 111,
	}, {
		153, 185, 107, 139, 126, 197, 185, 201, 154, 149, 154, 139, 154, 154, 154, 152,
		110, 122, 95, 79, 63, 31, 31, 153, 153, 168, 140, 198, 79,
		124, 138, 94, 153, 111, 149, 107, 167, 154, 154, 154,
		154, 196, 196, 167, 154, 152, 167, 182, 182, 134, 149, 136, 153, 121, 136, 137, 169, 194, 166, 167, 154, 167, 137, 182,
		COEFF_LAST(125, 110, 94, 110, 95, 79, 125, 111, 110, 78, 110, 111, 111, 95, 94, 108, 123, 108),
		121, 140, 61, 154, 107, 167, 91, 122, 107, 167, 139, 139,
		155, 154, 139, 153, 139, 123, 123, 63, 153, 166, 183, 140, 136, 153, 154, 166, 183, 140, 136, 153, 154,
		166, 183, 140, 136, 153, 154, 170, 153, 123, 123, 107, 121, 107, 121, 167, 151, 183, 140, 151, 183, 140,
	}, {
		153, 160, 107, 139, 126, 197, 185, 201, 154, 134, 154, 139, 154, 154, 183, 152,
		154, 137, 95, 79, 63, 31, 31, 153, 153, 168, 169, 198, 79,
		224, 167, 122, 153, 111, 149, 92, 167, 154, 154, 154,
		154, 196, 167, 167, 154, 152, 167, 182, 182, 134, 149, 136, 153, 121, 136, 122, 169, 208, 166, 167, 154, 152, 167, 182,
		COEFF_LAST(125, 110, 124, 110, 95, 94, 125, 111, 111, 79, 125, 126, 111, 111, 79, 108, 123, 93),
		121, 140, 61, 154, 107, 167, 91, 107, 107, 167, 139, 139,
		170, 154, 139, 153, 139, 123, 123, 63, 124, 166, 183, 140, 136, 153, 154, 166, 183, 140, 136, 153, 154,
		166, 183, 140, 136, 153, 154, 170, 153, 138, 138, 122, 121, 122, 121, 167, 151, 183, 140, 151, 183, 140,
	},
};

static void
put_contexts(struct writer * w, const struct slice * s)
{
	const unsigned kind = s->type == SLICE_I ? 0 : (s->type == SLICE_P) != s->cabac_init ? 1 : 2;
	const int32_t qp = MAX(0, MIN(51, s->qp));
	uint8_t state[(H_CONTEXT_COUNT + 3) & ~3] = { 0 };

	for (unsigned i = 0; i < H_CONTEXT_COUNT; i++) {
		/* 9.3.2.2: a state from 1 to 126 and which symbol is likely, here as one number */
		const int32_t slope = (contexts[kind][i] >> 4) * 5 - 45, offset = ((contexts[kind][i] & 15) << 3) - 16;
		const int32_t before = MAX(1, MIN(126, (slope * qp >> 4) + offset));

		state[i] = (uint8_t) (before <= 63 ? (63 - before) << 1 : (before - 64) << 1 | 1);
	}
	for (unsigned i = 0; i < sizeof(state); i += 4) {
		put(w, H_CONTEXTS + i, state[i] | (uint32_t) state[i + 1] << 8 | (uint32_t) state[i + 2] << 16 | (uint32_t) state[i + 3] << 24);
	}
	put(w, H_TRANSFER, H_KEEP);
}

static void
put_factors(struct writer * w, const struct hevc_scaling * s)
{
	uint8_t f[H_FACTOR_BYTES], * to = f;

	for (unsigned matrix = 0; matrix < 6; matrix++) {
		memcpy(to, s->small[matrix], 16);
		to += 16;
	}
	for (unsigned size = 1; size < 4; size++) {
		const unsigned side = 4U << size, shrink = size - 1;

		for (unsigned matrix = 0; matrix < 6; matrix += size == 3 ? 3 : 1) {
			uint8_t * block = to;

			for (unsigned y = 0; y < side; y++) {
				for (unsigned x = 0; x < side; x++) {
					*to++ = s->list[size - 1][matrix][(y >> shrink) * 8 + (x >> shrink)];
				}
			}
			if (size > 1) {
				*block = s->dc[size - 2][matrix];
			}
		}
	}
	for (unsigned i = 0; i < sizeof(f); i += 4) {
		put(w, H_FACTORS + i, f[i] | (uint32_t) f[i + 1] << 8 | (uint32_t) f[i + 2] << 16 | (uint32_t) f[i + 3] << 24);
	}
}

/* The slice for phase 2 */
static void
put_messages(struct writer * w, const struct picture * p, const struct slice * s, const struct candidates * c, int32_t poc, unsigned number)
{
	uint16_t m[3 + 2 * 16 * 8];
	unsigned n = 0;
	bool past = true;

	for (unsigned l = 0; l < 2; l++) {
		for (unsigned i = 0; i < s->active[l]; i++) {
			past = past && c->poc[s->list[l][i]] <= poc;
		}
	}
	m[n++] = (uint16_t) ((s->type == SLICE_I ? 1 : s->type == SLICE_P ? 2 : 3) | s->active[0] << 2 | s->active[1] << 6 |
	    (s->type != SLICE_I && past) << 10 | s->merge << 11 | (!s->motion || s->type != SLICE_B || s->collocated_l0) << 14);
	for (unsigned l = 0; l < 2; l++) {
		for (unsigned i = 0; i < s->active[l]; i++) {
			const unsigned at = s->list[l][i];
			const struct weight * k = &s->weight[l][i];

			m[n++] = (uint16_t) (c->slot[at] | c->long_term[at] << 4 | (s->weighted ? 3 << 5 : 0));
			m[n++] = (uint16_t) c->poc[at];
			if (s->weighted) {
				m[n++] = (uint16_t) (s->denominator | (k->luma & 0x1ff) << 3);
				m[n++] = (uint16_t) (k->luma_offset & 0xff);
				for (unsigned j = 0; j < 2; j++) {
					m[n++] = (uint16_t) (s->chroma_denominator | (k->chroma[j] & 0x1ff) << 3);
					m[n++] = (uint16_t) (k->chroma_offset[j] & 0xff);
				}
			}
		}
	}
	m[n++] = (uint16_t) ((s->beta & 15) | (s->tc & 15) << 4 | s->deblocking_off << 8 | s->across << 9 | p->pps->across_tiles << 10);
	m[n++] = (uint16_t) ((s->cb & 31) | (s->cr & 31) << 5);
	put(w, H_SLICECMDS, n | number << 8);
	for (unsigned i = 0; i < n; i++) {
		put(w, H_MESSAGES + 4 * i, m[i]);
	}
}

static void
put_parameters(struct writer * w, struct picture * p, const struct slice * s)
{
	const struct hevc_sps * q = p->sps;
	const struct hevc_pps * k = p->pps;

	put(w, H_SPS0, q->log2_block | (uint32_t) q->log2_ctb << 4 | (uint32_t) q->log2_transform << 8 | (uint32_t) q->log2_transform_most << 12 |
	    (uint32_t) q->bits << 16 | (uint32_t) q->bits << 20 | (uint32_t) q->depth_intra << 24 | (uint32_t) q->depth_inter << 28);
	/* (without PCM the fields say what the syntax's zeroes would: blocks of 8, samples of 1 bit) */
	put(w, H_SPS1, (q->pcm ? q->pcm_bits : 1U) | (q->pcm ? q->pcm_bits_chroma : 1U) << 4 | (q->pcm ? q->log2_pcm : 3U) << 8 |
	    (q->pcm ? q->log2_pcm_most : 3U) << 12 | 1U /* 4:2:0 */ << 16 | (uint32_t) q->amp << 18 | (uint32_t) q->pcm << 19 |
	    (uint32_t) q->scaling << 20 | (uint32_t) q->strong_intra << 21);
	put(w, H_PPS, (uint32_t) (q->log2_ctb - k->qp_depth) | (uint32_t) k->qp_delta << 4 | (uint32_t) k->transquant_bypass << 5 |
	    (uint32_t) k->transform_skip << 6 | (uint32_t) k->sign_hiding << 7 | ((uint32_t) (k->cb + s->cb) & 255) << 8 |
	    ((uint32_t) (k->cr + s->cr) & 255) << 16 | (uint32_t) k->constrained_intra << 24);
	if (s->first && q->scaling) {
		put_factors(w, k->scaling ? &k->lists : &q->lists);
	}
	if (!s->dependent) {
		p->start = s->address % q->across | s->address / q->across << 16;
	}
	put(w, H_SLICESTART, p->start);
}

/*
 * A tile's beginning (or with wavefronts a row's), or a slice's in the middle of one. The hardware goes on by itself to its
 * end, or in a row to where the next row needs the contexts.
 */
static void
put_entry(struct writer * w, const struct picture * p, bool slice, bool qp, uint32_t tile_x, uint32_t tile_y, uint32_t x, uint32_t y)
{
	const struct hevc_sps * q = p->sps;
	const uint32_t side = 1U << q->log2_ctb;
	const uint32_t end_x = p->column[tile_x + 1] - 1, end_y = p->pps->wavefront ? y : p->line[tile_y + 1] - 1;
	/* the size of the block at that end, which the picture's edge may cut */
	const uint32_t wide = end_x + 1 == q->across && q->width % side ? q->width % side : side;
	const uint32_t high = end_y + 1 == q->down && q->height % side ? q->height % side : side;

	put(w, H_TILESTART, p->column[tile_x] | p->line[tile_y] << 16);
	put(w, H_TILEEND, end_x | end_y << 16);
	if (slice) {
		put(w, H_BEGINTILEEND, end_x | end_y << 16);
	}
	put(w, H_SLICE, w->slice_word | wide << 17 | high << 24);
	if (qp) {
		put(w, H_QP, (uint32_t) (6 * (q->bits - 8) + w->qp));
	}
	put(w, H_MODE, (p->pps->wavefront ? 1 : 0xffff) | (uint32_t) (end_x + 1 == q->across) << 17 | (uint32_t) (end_y + 1 == q->down) << 18);
	put(w, H_CONTROL, x | y << 16);
	w->tile_x = tile_x;
	w->tile_y = tile_y;
	w->x = x;
	w->y = y;
}

/* With wavefronts: the second block of row Y is done, whose contexts the next row begins with; and on */
static void
put_row_pause(struct writer * w, const struct picture * p, uint32_t y)
{
	put(w, H_STATUS, y << 18 | 1 << 5 | 5);
	put(w, H_TRANSFER, H_KEEP);
	put(w, H_MODE, y + 1 == p->sps->down ? 0x70000 : 0x30000);
	put(w, H_CONTROL, y << 16 | 2);
}

/* The tiles or rows the slice goes through until the one with block X,Y, each waited for and the next begun */
static void
put_until(struct writer * w, const struct picture * p, uint32_t x, uint32_t y)
{
	const struct hevc_sps * q = p->sps;

	if (p->pps->wavefront) {
		while (w->y < y) {
			if (q->across > 2) {
				put_row_pause(w, p, w->y);
			}
			put(w, H_STATUS, w->y << 18 | (q->across - 1) << 5 | 2);
			put(w, H_TRANSFER, q->across == 2 ? H_KEEP : H_TAKE_BACK);
			put_entry(w, p, false, true, 0, 0, 0, w->y + 1);
		}
		return;
	}
	while (x < p->column[w->tile_x] || x >= p->column[w->tile_x + 1] || y >= p->line[w->tile_y + 1]) {
		const bool last = w->tile_x + 1u == p->pps->tiles_across;
		const uint32_t tx = last ? 0 : w->tile_x + 1, ty = w->tile_y + last;

		if (ty >= p->pps->tiles_down) {
			w->full = true;         /* (a slice that ends before it begins) */
			return;
		}
		put(w, H_STATUS, (p->line[w->tile_y + 1] - 1) << 18 | (p->column[w->tile_x + 1] - 1) << 5 | 2);
		put(w, H_TRANSFER, H_TAKE_BACK);
		put_entry(w, p, false, true, tx, ty, p->column[tx], p->line[ty]);
	}
}

/* The slice before S (or the picture, S NULL) ends with block X,Y */
static void
put_end(struct writer * w, const struct picture * p, uint32_t x, uint32_t y, const struct slice * s)
{
	const struct hevc_sps * q = p->sps;
	const uint32_t next_x = s ? s->address % q->across : 0, next_y = s ? s->address / q->across : q->down;

	put_until(w, p, x, y);
	if (p->pps->wavefront && w->x < 2 && q->across > 2 && (w->y < next_y || next_x > 2)) {
		put_row_pause(w, p, y);
	}
	put(w, H_STATUS, y << 18 | x << 5 | 1);
	if (s && p->pps->wavefront && (next_x == 2 || (q->across == 2 && w->y < next_y))) {
		put(w, H_TRANSFER, H_KEEP);
	}
}

/* Blocks in the order they are coded, tile by tile: the one before block X,Y */
static void
block_before(const struct picture * p, uint32_t * x, uint32_t * y)
{
	unsigned tx = 0, ty = 0;

	while (*x >= p->column[tx + 1]) {
		tx++;
	}
	while (*y >= p->line[ty + 1]) {
		ty++;
	}
	if (*x > p->column[tx]) {
		(*x)--;
	} else if (*y > p->line[ty]) {
		*x = p->column[tx + 1] - 1;
		(*y)--;
	} else if (tx > 0) {
		*x = p->column[tx] - 1;
		*y = p->line[ty + 1] - 1;
	} else {
		*x = p->sps->across - 1;
		*y = p->line[ty] - 1;
	}
}

static void
put_slice(struct writer * w, struct picture * p, const struct slice * s, const struct candidates * c, int32_t poc, unsigned number, size_t at,
    size_t bytes)
{
	const struct hevc_sps * q = p->sps;
	const uint32_t x = s->address % q->across, y = s->address / q->across;
	unsigned tx = 0, ty = 0;
	bool begin = true;              /* with new contexts */

	if (!s->first) {
		uint32_t end_x = x, end_y = y;

		block_before(p, &end_x, &end_y);
		put_end(w, p, end_x, end_y, s);
		while (x >= p->column[tx + 1]) {
			tx++;
		}
		while (y >= p->line[ty + 1]) {
			ty++;
		}
		begin = !s->dependent || (p->pps->wavefront ? x == 0 : x == p->column[tx] && y == p->line[ty]);
	}
	put(w, H_BFBASE, (uint32_t) (at >> 6));
	put(w, H_BFNUM, (uint32_t) bytes);
	put(w, H_BFCONTROL, (at & 63) | 128);
	put(w, H_BFCONTROL, (at & 63) | 64);
	if (begin) {
		if (s->dependent && p->pps->wavefront && q->across > 1) {
			put(w, H_TRANSFER, H_TAKE_BACK);        /* (those of the row above) */
		} else {
			put_contexts(w, s);
		}
	}
	w->slice_word = s->merge | (uint32_t) s->active[0] << 4 | (uint32_t) s->active[1] << 8 | (uint32_t) s->type << 12 | (uint32_t) s->sao[0] << 14 |
	    (uint32_t) s->sao[1] << 15 | (uint32_t) (s->type == SLICE_B && s->mvd_l1_zero) << 16;
	w->qp = s->qp;
	put_messages(w, p, s, c, poc, number);
	put_parameters(w, p, s);
	put_entry(w, p, !s->dependent, begin, p->pps->wavefront ? 0 : tx, p->pps->wavefront ? 0 : ty, x, y);
}

/* ---- A picture ---- */

static bool
picture_of(struct picture * p, const struct hevc_sps * q, const struct hevc_pps * k)
{
	memset(p, 0, sizeof(*p));
	p->sps = q;
	p->pps = k;
	for (unsigned i = 0; i < k->tiles_across; i++) {
		p->column[i + 1] = i + 1u == k->tiles_across ? q->across : k->uniform ? (i + 1) * q->across / k->tiles_across : p->column[i] + k->wide[i];
	}
	for (unsigned i = 0; i < k->tiles_down; i++) {
		p->line[i + 1] = i + 1u == k->tiles_down ? q->down : k->uniform ? (i + 1) * q->down / k->tiles_down : p->line[i] + k->high[i];
	}
	for (unsigned i = 0; i < k->tiles_across; i++) {
		if (p->column[i + 1] <= p->column[i] || p->column[i + 1] > q->across) {
			return false;
		}
	}
	for (unsigned i = 0; i < k->tiles_down; i++) {
		if (p->line[i + 1] <= p->line[i] || p->line[i + 1] > q->down) {
			return false;
		}
	}
	return true;
}

enum hevc_result
hevc_picture(struct hevc * h, const uint8_t * data, size_t n, unsigned length, struct hevc_job * job)
{
	struct bits * b = malloc(sizeof(*b));
	struct slice s = { 0 };
	struct picture p = { 0 };
	struct candidates c = { 0 };
	struct writer w = { .job = job };
	enum hevc_result r = HEVC_OK;
	unsigned slices = 0, frame = HEVC_NO_FRAME;
	int32_t poc = 0;

	job->count = 0;
	job->frame = job->collocated = HEVC_NO_FRAME;
	job->motion = job->first = false;
	job->missing = 0;
	if (b == NULL) {
		return bad(h, HEVC_BAD, "no memory");
	}
	for (size_t at = 0; r == HEVC_OK && at + length <= n;) {
		size_t bytes = 0;
		const uint8_t * nal;
		unsigned type, layer;

		for (unsigned i = 0; i < length; i++) {
			bytes = bytes << 8 | data[at + i];
		}
		at += length;
		if (bytes > n - at) {
			r = bad(h, HEVC_BAD, "a NAL of %zu bytes where %zu are left", bytes, n - at);
			break;
		}
		nal = data + at;
		at += bytes;
		if (bytes < 3) {
			continue;
		}
		type = nal[0] >> 1 & 63;
		layer = nal[1] & 7;             /* (and one) */
		if ((nal[0] & 1) != 0 || nal[1] >> 3 != 0) {
			continue;               /* (another view or an enhancement) */
		}
		if (type >= 32 && type <= 34 && slices == 0) {
			r = hevc_parameters(h, nal, bytes);
			continue;
		}
		if (type > 21 || (type > 9 && type < 16)) {
			if (type == 36 || type == 37) {
				h->begun = false;       /* (the end of a sequence: the next picture begins one) */
			}
			continue;
		}
		bits_of(b, nal + 2, MIN(bytes - 2, HEADER_BYTES));
		r = slice_header(h, b, type, &s);
		if (r != HEVC_OK) {
			break;
		}
		if ((slices == 0) != s.first) {
			r = bad(h, HEVC_BAD, slices == 0 ? "a picture without its first slice" : "two pictures in one packet");
			break;
		}
		if (s.first) {
			const bool random = type >= 16, idr = type == 19 || type == 20, leaves = type == 8 || type == 9;
			const struct hevc_pps * k = &h->pps[s.pps];
			const struct hevc_sps * q = &h->sps[k->sps];
			const bool same = h->active != NULL && memcmp(&h->current, q, sizeof(*q)) == 0;
			const bool begins = random && (idr || type <= 18 || !h->begun || !same);
			int32_t low, before, full;

			if (!h->begun && !random) {
				r = bad(h, HEVC_NOT_DECODABLE, "the film does not begin here");
				break;
			}
			if (leaves && h->skip_leading) {
				r = bad(h, HEVC_NOT_DECODABLE, "a picture that needs what came before the beginning");
				break;
			}
			if (begins) {
				h->skip_leading = true;
				hevc_forget(h);
				h->begun = true;
				job->first = true;
			} else if (random) {
				h->skip_leading = false;
			}
			if (k->wavefront && k->tiles && k->tiles_across * k->tiles_down > 1) {
				r = bad(h, HEVC_UNSUPPORTED, "tiles and wavefronts together");
				break;
			}
			if (!same) {
				if (!begins) {
					r = bad(h, HEVC_BAD, "another SPS in the middle of a sequence");
					break;
				}
				h->generation += h->active == NULL || h->current.width != q->width || h->current.height != q->height ||
				    h->current.bits != q->bits || h->current.pictures != q->pictures;
				h->current = *q;
				h->active = &h->current;
			}
			if (!picture_of(&p, h->active, k)) {
				r = bad(h, HEVC_BAD, "tiles that are not in the picture");
				break;
			}
			/* 8.3.1: the whole order count from its lower bits, near the last one's */
			low = 1 << h->active->log2_poc;
			before = begins ? 0 : h->poc_before;
			full = before - (int32_t) ((uint32_t) before & (uint32_t) (low - 1));
			if (!begins) {
				const int32_t was = before - full, is = (int32_t) s.poc_low;

				full += is < was && was - is >= low / 2 ? low : is > was && is - was > low / 2 ? -low : 0;
			}
			poc = full + (int32_t) s.poc_low;
			if (layer == 1 && !(type >= 6 && type <= 9) && (type >= 16 || (type & 1))) {
				h->poc_before = poc;
			}
			if (idr) {
				hevc_forget(h);
				h->begun = true;
			}
			references(h, &s, poc, &c);
			for (frame = 0; frame <= h->active->pictures && h->frame[frame].held; frame++) {
			}
			if (frame > h->active->pictures) {
				r = bad(h, HEVC_BAD, "no frame is free");
				break;
			}
			job->frame = (uint8_t) frame;
			memset(job->references, frame, sizeof(job->references));
			for (unsigned i = 0; i < c.count; i++) {
				if (c.frame[i] != HEVC_NO_FRAME) {
					job->references[i] = c.frame[i];
				} else if (s.type != SLICE_I) {
					job->missing++;
				}
			}
			if (leaves && job->missing) {
				/* (a seek that nobody told of: this one belongs to what was before it) */
				r = bad(h, HEVC_NOT_DECODABLE, "a picture that needs what came before the beginning");
				break;
			}
			/* a picture nothing of its own layer refers to is no other's collocated one, if its layer is the highest */
			job->motion = h->active->temporal_motion && (h->active->layers > layer || (type & 1) || type >= 16);
			job->rows = h->active->down;
			job->size = h->active->height << 16 | h->active->width;
			job->poc = (uint32_t) poc;
			job->config = h->active->bits | (uint32_t) h->active->bits << 4 | (h->active->bits > 8 ? 3U << 8 : 0) |
			    (uint32_t) h->active->log2_ctb << 10 | (uint32_t) k->constrained_intra << 13 | (uint32_t) h->active->strong_intra << 14 |
			    (uint32_t) job->motion << 15 | (uint32_t) k->log2_merge << 16 | (uint32_t) s.motion << 19 |
			    (uint32_t) h->active->pcm_unfiltered << 20 | ((uint32_t) k->cb & 31) << 21 | ((uint32_t) k->cr & 31) << 26;
		} else if (&h->pps[s.pps] != p.pps) {
			/* (another PPS for another slice of the picture: its tiles are the same, by the standard) */
			const uint32_t start = p.start;

			if (!picture_of(&p, h->active, &h->pps[s.pps])) {
				r = bad(h, HEVC_BAD, "tiles that are not in the picture");
				break;
			}
			p.start = start;
		}
		if (!s.dependent && s.type != SLICE_I) {
			if (c.count == 0 || c.count != s.set_total) {
				r = bad(h, HEVC_BAD, "slices of one picture with other references");
				break;
			}
			lists(&s, &c);
			if (s.motion) {
				const uint8_t f = c.frame[s.list[s.collocated_l0 ? 0 : 1][s.collocated]];

				if (f == HEVC_NO_FRAME || !h->frame[f].motion) {
					/* phase 2 would read motion that is not there */
					r = bad(h, HEVC_NOT_DECODABLE, "the picture whose motion this one needs is not here");
					break;
				}
				job->collocated = f;
			}
		}
		if (s.data >= bytes) {
			r = bad(h, HEVC_BAD, "a slice without data");
			break;
		}
		put_slice(&w, &p, &s, &c, poc, slices++, (size_t) (nal - data) + s.data, bytes - s.data);
	}
	free(b);
	if (r == HEVC_OK && slices == 0) {
		r = bad(h, HEVC_NO_PICTURE, "a packet without a picture");
	}
	if (r == HEVC_OK) {
		put_end(&w, &p, p.sps->across - 1, p.sps->down - 1, NULL);
		if (w.full) {
			r = bad(h, HEVC_BAD, "a command list that ends nowhere");
		}
	}
	if (r == HEVC_OK) {
		h->frame[frame].held = true;
		h->frame[frame].long_term = false;
		h->frame[frame].motion = job->motion;
		h->frame[frame].poc = poc;
	}
	return r;
}
