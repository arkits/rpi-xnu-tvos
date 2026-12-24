/*
 * A model of the Pi 4's HEVC decoder, which knows the registers' values, the command list and the memory they name, and
 * nothing of the driver. From them it writes an HEVC stream of its own: parameter sets and slice headers that say what the
 * registers say, before the slices' arithmetic code as it is. libavcodec decodes that, and the picture goes into memory
 * in the hardware's columns. A register with a wrong value is then a wrong picture, or one that does not decode.
 *
 * What the registers mean is known from Linux's driver for the hardware (hevc_d). What the hardware does with a list that is
 * wrong is not known: the model stops and says "hevc: BAD: ..." on stderr. What it checks besides: that entries follow each
 * other through the picture without a gap, that references and motion are at the addresses where such a picture was put, and
 * that phase 2 is given what the phase 1 before it left.
 *
 * RPX_HEVC_SMALL=N: phase 1 finds its memory for coefficients and for blocks too small until each is N MB, to test that.
 * RPX_HEVC_BROKEN=wrong: a word of each picture is another one; =dead: no phase ever ends; =dies: none does after 60 pictures.
 */
#include "model.h"
#include <libavcodec/avcodec.h>
#include <libavutil/log.h>
#include <libavutil/pixdesc.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The registers, as numbers of words */
#define R(offset) ((offset) / 4)
enum {
	SPS0 = 0x00, SPS1 = 0x04, PPS = 0x08, SLICE = 0x0c, TILESTART = 0x10, TILEEND = 0x14, SLICESTART = 0x18, MODE = 0x1c, QP = 0x30,
	CONTROL = 0x34, STATUS = 0x38, VERSION = 0x3c, BFBASE = 0x40, BFNUM = 0x44, BFCONTROL = 0x48, PUWBASE = 0x50, PUWSTRIDE = 0x54,
	COEFFWBASE = 0x58, COEFFWSTRIDE = 0x5c, SLICECMDS = 0x60, BEGINTILEEND = 0x64, TRANSFER = 0x68, CFBASE = 0x6c, CFNUM = 0x70,
	CFSTATUS = 0x74, CONTEXTS = 0x1000, FACTORS = 0x2000, MESSAGES = 0x4000, PURBASE = 0x8000, PURSTRIDE = 0x8004, COEFFRBASE = 0x8008,
	COEFFRSTRIDE = 0x800c, NUMROWS = 0x8010, CONFIG2 = 0x8014, OUTYBASE = 0x8018, OUTYSTRIDE = 0x801c, OUTCBASE = 0x8020,
	OUTCSTRIDE = 0x8024, FRAMESIZE = 0x802c, MVBASE = 0x8030, MVSTRIDE = 0x8034, COLBASE = 0x8038, COLSTRIDE = 0x803c, CURRPOC = 0x8040,
	REFERENCE = 0x9000,
	KEEP = 0x14500, TAKE_BACK = 0x14014, REGISTERS = 0xa000 / 4, MOST_SLICES = 600,
};

struct segment {
	uint32_t base, bytes, control, start_x, start_y, slice_start, sps0, sps1, pps, slice, qp;
	bool dependent, contexts, has_qp;
	uint8_t state[156];
	uint16_t message[260];
	unsigned messages;
};

struct phase1 {                 /* what phase 1 leaves for phase 2, by the token it put into the memory for it */
	uint32_t token;
	struct segment * segment;
	unsigned segments;
	bool wavefront;
	uint32_t column[21], line[23];
	unsigned across, down;  /* tiles */
	uint8_t factors[4064];
	bool has_factors;
};

struct frame { uint64_t luma, motion; int32_t poc; bool lasting; uint64_t age; };

struct hevc_model {
	struct hevc_model_memory memory;
	uint32_t reg[REGISTERS];
	struct phase1 run[4];
	unsigned next_run;
	uint32_t token, size;
	struct frame frame[20];
	unsigned frames;
	uint64_t pictures;
	unsigned faults;
	int log_faults;
	AVCodecContext * codec;
	uint8_t * packet, * sets;
	size_t packet_size, packet_room, sets_size;
};

static __thread struct hevc_model * logging;

static bool
bad(struct hevc_model * m, const char * format, ...)
{
	va_list ap;

	if (m->faults++ < 40) {
		va_start(ap, format);
		fprintf(stderr, "hevc: BAD: picture %llu: ", (unsigned long long) m->pictures);
		vfprintf(stderr, format, ap);
		fputc('\n', stderr);
		va_end(ap);
	}
	return false;
}

/* ---- Writing a stream ---- */

struct out { uint8_t bytes[16384]; size_t bits; };

static void
u(struct out * o, unsigned n, uint32_t v)
{
	while (n-- > 0) {
		if (o->bits % 8 == 0) {
			o->bytes[o->bits / 8] = 0;
		}
		o->bytes[o->bits / 8] |= (uint8_t) ((v >> n & 1) << (7 - o->bits % 8));
		o->bits++;
	}
}

static void
ue(struct out * o, uint32_t v)
{
	unsigned n = 0;

	while ((v + 1) >> (n + 1)) {
		n++;
	}
	u(o, n, 0);
	u(o, n + 1, v + 1);
}

static void
se(struct out * o, int32_t v)
{
	ue(o, v > 0 ? 2 * (uint32_t) v - 1 : 2 * (uint32_t) -v);
}

static void
append(struct hevc_model * m, const uint8_t * p, size_t n)
{
	if (m->packet_size + n + 64 > m->packet_room) {
		m->packet_room = (m->packet_size + n + 64) * 2;
		m->packet = realloc(m->packet, m->packet_room);
	}
	memcpy(m->packet + m->packet_size, p, n);
	m->packet_size += n;
}

/* A NAL of TYPE: O with its last bit and its emulation prevention bytes, then N bytes that have theirs */
static void
nal(struct hevc_model * m, unsigned type, struct out * o, const uint8_t * data, size_t n)
{
	const uint8_t head[6] = { 0, 0, 0, 1, (uint8_t) (type << 1), 1 };
	uint8_t escaped[sizeof(o->bytes) * 3 / 2];
	size_t size = 0;
	unsigned zeroes = 0;

	if (type != 36) {
		u(o, 1, 1);
		while (o->bits % 8) {
			u(o, 1, 0);
		}
	}
	for (size_t i = 0; i < o->bits / 8; i++) {
		if (zeroes >= 2 && o->bytes[i] <= 3) {
			escaped[size++] = 3;
			zeroes = 0;
		}
		zeroes = o->bytes[i] == 0 ? zeroes + 1 : 0;
		escaped[size++] = o->bytes[i];
	}
	append(m, head, 6);
	append(m, escaped, size);
	if (n) {
		append(m, data, n);
	}
}

static void
profile(struct out * o)
{
	u(o, 2, 0), u(o, 1, 0), u(o, 5, 2);     /* Main 10 */
	u(o, 32, 0x20000000);
	u(o, 4, 9), u(o, 32, 0), u(o, 12, 0);
	u(o, 8, 186);                           /* level 6.2 */
}

static void
vps(struct hevc_model * m)
{
	struct out o = { .bits = 0 };

	u(&o, 4, 0), u(&o, 2, 3), u(&o, 6, 0), u(&o, 3, 0), u(&o, 1, 1), u(&o, 16, 0xffff);
	profile(&o);
	u(&o, 1, 1), ue(&o, 15), ue(&o, 0), ue(&o, 0);
	u(&o, 6, 0), ue(&o, 0), u(&o, 1, 0), u(&o, 1, 0);
	nal(m, 32, &o, NULL, 0);
}

static void
sps(struct hevc_model * m, const struct segment * s)
{
	const uint32_t a = s->sps0, b = s->sps1, size = m->reg[R(FRAMESIZE)];
	struct out o = { .bits = 0 };

	u(&o, 4, 0), u(&o, 3, 0), u(&o, 1, 1);
	profile(&o);
	ue(&o, 0), ue(&o, b >> 16 & 3), ue(&o, size & 0xffff), ue(&o, size >> 16), u(&o, 1, 0);
	ue(&o, (a >> 16 & 15) - 8), ue(&o, (a >> 20 & 15) - 8);
	ue(&o, 12);                             /* order counts of 16 bits, as the messages have them */
	u(&o, 1, 1), ue(&o, 15), ue(&o, 0), ue(&o, 0);
	ue(&o, (a & 15) - 3), ue(&o, (a >> 4 & 15) - (a & 15)), ue(&o, (a >> 8 & 15) - 2), ue(&o, (a >> 12 & 15) - (a >> 8 & 15));
	ue(&o, a >> 28), ue(&o, a >> 24 & 15);
	u(&o, 1, b >> 20 & 1);
	if (b >> 20 & 1) {
		u(&o, 1, 0);                    /* (the PPS has them) */
	}
	u(&o, 1, b >> 18 & 1), u(&o, 1, 1), u(&o, 1, b >> 19 & 1);
	if (b >> 19 & 1) {
		u(&o, 4, (b & 15) - 1), u(&o, 4, (b >> 4 & 15) - 1), ue(&o, (b >> 8 & 15) - 3), ue(&o, (b >> 12 & 15) - (b >> 8 & 15));
		u(&o, 1, m->reg[R(CONFIG2)] >> 20 & 1);
	}
	ue(&o, 0), u(&o, 1, 1), ue(&o, 0);      /* no sets; long-term references, none listed */
	u(&o, 1, 1), u(&o, 1, b >> 21 & 1), u(&o, 1, 0), u(&o, 1, 0);
	nal(m, 33, &o, NULL, 0);
}

static unsigned
diagonal(unsigned side, unsigned order[64])
{
	unsigned n = 0;

	for (unsigned d = 0; d < 2 * side - 1; d++) {
		for (unsigned x = 0; x <= d; x++) {
			if (x < side && d - x < side) {
				order[n++] = (d - x) << 8 | x;
			}
		}
	}
	return n;
}

static bool
factors(struct hevc_model * m, struct out * o, const uint8_t * f)
{
	for (unsigned size = 0; size < 4; size++) {
		const unsigned side = 4U << size, small = size == 0 ? 4 : 8, shrink = side / small;
		unsigned order[64];
		const unsigned n = diagonal(small, order);

		for (unsigned matrix = 0; matrix < (size == 3 ? 2 : 6); matrix++, f += side * side) {
			int32_t last = 8;

			for (unsigned y = 0; y < side; y++) {
				for (unsigned x = 0; x < side; x++) {
					if (f[y * side + x] != f[y / shrink * shrink * side + x / shrink * shrink] && (x >= shrink || y >= shrink)) {
						return bad(m, "scaling factors of %ux%u that are none", side, side);
					}
				}
			}
			u(o, 1, 1);
			if (size > 1) {
				se(o, f[0] - 8);
				last = f[0];
			}
			for (unsigned i = 0; i < n; i++) {
				const unsigned x = (order[i] & 255) * shrink, y = (order[i] >> 8) * shrink;
				/* (the first one stands for the mean: what its neighbours in its square say) */
				const int32_t v = i == 0 && size > 1 ? f[1] : f[y * side + x];

				se(o, (int8_t) (v - last));
				last = v;
			}
		}
	}
	return true;
}

static bool
pps(struct hevc_model * m, const struct phase1 * p, bool weighted, bool weighted_both)
{
	const uint32_t k = p->segment[0].pps, c = m->reg[R(CONFIG2)], ctb = p->segment[0].sps0 >> 4 & 15;
	struct out o = { .bits = 0 };
	const bool tiles = p->across * p->down > 1;

	ue(&o, 0), ue(&o, 0), u(&o, 1, 1), u(&o, 1, 0), u(&o, 3, 0);
	u(&o, 1, k >> 7 & 1), u(&o, 1, 1), ue(&o, 0), ue(&o, 0), se(&o, 0);
	u(&o, 1, k >> 24 & 1), u(&o, 1, k >> 6 & 1), u(&o, 1, k >> 4 & 1);
	if (k >> 4 & 1) {
		ue(&o, ctb - (k & 15));
	} else if ((k & 15) != ctb) {
		return bad(m, "QP groups of %u without QP differences", 1U << (k & 15));
	}
	if ((k >> 24 & 1) != (c >> 13 & 1)) {
		return bad(m, "constrained intra prediction: %u in phase 1, %u in phase 2", k >> 24 & 1, c >> 13 & 1);
	}
	se(&o, (int32_t) (c << 6) >> 27), se(&o, (int32_t) (c << 1) >> 27);
	u(&o, 1, 1), u(&o, 1, weighted), u(&o, 1, weighted_both), u(&o, 1, k >> 5 & 1), u(&o, 1, tiles), u(&o, 1, p->wavefront);
	if (tiles) {
		ue(&o, p->across - 1), ue(&o, p->down - 1), u(&o, 1, 0);
		for (unsigned i = 0; i + 1 < p->across; i++) {
			ue(&o, p->column[i + 1] - p->column[i] - 1);
		}
		for (unsigned i = 0; i + 1 < p->down; i++) {
			ue(&o, p->line[i + 1] - p->line[i] - 1);
		}
		u(&o, 1, p->segment[0].message[p->segment[0].messages - 2] >> 10 & 1);
	}
	u(&o, 1, 1);                            /* filters across slices, if the slice says so */
	u(&o, 1, 1), u(&o, 1, 1), u(&o, 1, 0), se(&o, 0), se(&o, 0);
	u(&o, 1, p->has_factors);
	if (p->has_factors && !factors(m, &o, p->factors)) {
		return false;
	}
	u(&o, 1, 1), ue(&o, (c >> 16 & 7) - 2), u(&o, 1, 0), u(&o, 1, 0);
	nal(m, 34, &o, NULL, 0);
	return true;
}

/* ---- Phase 1: the list ---- */

/* The contexts' first values for QP (tables 9-5 to 9-37), enough to tell the three kinds apart and a wrong QP */
static int
context_kind(const uint8_t state[156], int qp)
{
	/* SAO type, the split flags, last positions' first two, transform skip, the last significant ones */
	static const uint8_t at[] = { 0, 1, 2, 3, 4, 40, 41, 64, 65, 100, 101, 110, 112, 113, 152, 153 };
	static const uint8_t value[3][16] = {
		{ 153, 200, 139, 141, 157, 140, 92, 110, 110, 91, 171, 139, 111, 111, 139, 111 },
		{ 153, 185, 107, 139, 126, 154, 196, 125, 110, 121, 140, 139, 155, 154, 183, 140 },
		{ 153, 160, 107, 139, 126, 154, 196, 125, 110, 121, 140, 139, 170, 154, 183, 140 },
	};

	qp = qp < 0 ? 0 : qp > 51 ? 51 : qp;
	for (int kind = 0; kind < 3; kind++) {
		bool same = true;

		for (unsigned i = 0; i < sizeof(at); i++) {
			const int m = (value[kind][i] >> 4) * 5 - 45, n = ((value[kind][i] & 15) << 3) - 16;
			int s = ((m * qp) >> 4) + n;

			s = s < 1 ? 1 : s > 126 ? 126 : s;
			same = same && state[at[i]] == (s <= 63 ? (63 - s) * 2 : (s - 64) * 2 + 1);
		}
		if (same) {
			return kind;
		}
	}
	return -1;
}

static bool
edge(uint32_t * edges, unsigned * count, unsigned most, uint32_t from, uint32_t to)
{
	/* the tiles come in order: each begins where another ends, or is one seen before */
	for (unsigned i = 0; i < *count; i++) {
		if (edges[i] == from && edges[i + 1] == to) {
			return true;
		}
	}
	if (edges[*count] != from || *count == most || to <= from) {
		return false;
	}
	edges[++*count] = to;
	return true;
}

static bool
phase1(struct hevc_model * m, struct phase1 * p, uint32_t count, uint32_t * done)
{
	uint32_t (*list)[2] = malloc(count * 8UL + 8);
	uint32_t * r = m->reg;
	struct segment s = { 0 };
	bool ok = false, going = false, waited = true, ended = false, begun_stream = false, row_paused = false, kept = false, kept_row = false;
	uint32_t x = 0, y = 0, across = 0, down = 0, last_x = 0, last_y = 0;    /* the entry's first block; the slice's last */

	free(p->segment);
	memset(p, 0, sizeof(*p));
	p->segment = calloc(MOST_SLICES, sizeof(*p->segment));
	if (!m->memory.read(m->memory.opaque, (uint64_t) r[R(CFBASE)] << 6, list, count * 8UL)) {
		free(list);
		return bad(m, "the command list is not in memory");
	}
	for (*done = 0; *done < count; ++*done) {
		const uint32_t a = list[*done][0], v = list[*done][1];

#define NEED(what, ...) if (!(what)) { bad(m, "command %u (%#x = %#x): " , *done, a, v); bad(m, __VA_ARGS__); goto out; }
		NEED((a & 3) == 0 && (a <= TRANSFER || (a >= CONTEXTS && a < CONTEXTS + 156) || (a >= FACTORS && a < FACTORS + 4064) ||
		    (a >= MESSAGES && a < MESSAGES + 260 * 4)), "not a register of the list's");
		NEED(!going || a == STATUS, "the decoder is not waited for");
		r[R(a)] = v;
		if (a >= CONTEXTS && a < CONTEXTS + 156) {
			memcpy(s.state + (a - CONTEXTS), &v, 4);
			s.contexts = true;
		} else if (a >= FACTORS && a < FACTORS + 4064) {
			memcpy(p->factors + (a - FACTORS), &v, 4);
			p->has_factors = true;
		} else if (a >= MESSAGES) {
			NEED((a - MESSAGES) / 4 < s.messages, "more messages than were said");
			s.message[(a - MESSAGES) / 4] = (uint16_t) v;
		}
		switch (a) {
		case BFBASE:
			NEED(ended || p->segments == 0, "the slice before is not at its end");
			memset(&s, 0, sizeof(s));
			s.base = v;
			begun_stream = true;
			break;
		case BFNUM: s.bytes = v; break;
		case BFCONTROL:
			NEED((s.control == 0) == ((v & 128) != 0), "stopped, then started");
			s.control = v;
			break;
		case SLICECMDS:
			s.messages = v & 0xff;
			NEED(s.messages >= 3 || (v & 255) == 3, "a slice of %u messages", s.messages);
			if ((v & 0xff) == 0 || s.messages > 259) { goto out; }
			break;
		case QP: s.qp = v; s.has_qp = true; break;
		case BEGINTILEEND:
			NEED(v == r[R(TILEEND)], "a tile with two ends");
			s.dependent = false;
			break;
		case TRANSFER:
			NEED(v == KEEP || v == TAKE_BACK, "contexts neither kept nor taken back");
			NEED(v == KEEP || kept, "contexts taken back that nobody kept");
			kept = kept || v == KEEP;
			/* (kept at the end of a row of two blocks, they are the next row's as they are) */
			if (v == TAKE_BACK || (p->wavefront && across == 2 && !ended)) {
				s.contexts = true;
			}
			break;
		case CONTROL: {
			const uint32_t cx = v & 0xffff, cy = v >> 16, mode = r[R(MODE)], pause = mode & 0xffff;
			const uint32_t tx0 = r[R(TILESTART)] & 0xffff, ty0 = r[R(TILESTART)] >> 16, tx1 = r[R(TILEEND)] & 0xffff, ty1 = r[R(TILEEND)] >> 16;

			if (row_paused) {
				/* on from the third block of a row */
				NEED(cx == 2 && cy == y && pause == 0, "a row that goes on elsewhere");
				NEED((mode >> 17 & 1) == 1 && (mode >> 18 & 1) == (y + 1 == down), "MODE's last column and row");
				row_paused = false;
				going = true;
				waited = false;
				kept_row = true;
				break;
			}
			if (across == 0) {
				const uint32_t side = r[R(SPS0)] >> 4 & 15;

				NEED(side >= 4 && side <= 6, "blocks of %u", 1U << side);
				p->wavefront = pause == 1;
			}
			NEED(pause == (p->wavefront ? 1 : 0xffff), "MODE's pause");
			if (begun_stream) {
				/* a slice's first entry */
				NEED(s.bytes != 0 && (s.control & 192) == 64 && s.messages >= 3, "a slice without its bytes or messages");
				NEED(p->segments < MOST_SLICES, "too many slices");
				s.start_x = cx, s.start_y = cy;
				s.slice_start = r[R(SLICESTART)];
				s.dependent = !(*done >= 4 && (list[*done - 4][0] == BEGINTILEEND || list[*done - 3][0] == BEGINTILEEND));
				s.sps0 = r[R(SPS0)], s.sps1 = r[R(SPS1)], s.pps = r[R(PPS)], s.slice = r[R(SLICE)] & 0x1ffff;
				NEED(s.dependent || (s.contexts && s.has_qp), "a new slice without contexts or QP");
				NEED(s.contexts == s.has_qp, "contexts without QP, or QP without contexts");
				NEED(s.dependent || s.slice_start == (cx | cy << 16), "a slice that begins at %#x, not %#x", v, s.slice_start);
				if (p->segments) {
					/* where the slice before ended */
					uint32_t nx = last_x, ny = last_y;
					unsigned tx = 0, ty = 0;

					while (tx + 1 < p->across && nx >= p->column[tx + 1]) { tx++; }
					while (ty + 1 < p->down && ny >= p->line[ty + 1]) { ty++; }
					if (++nx == (p->wavefront ? across : p->column[tx + 1])) {
						nx = p->wavefront ? 0 : p->column[tx];
						if (++ny == p->line[ty + 1] && !p->wavefront) {
							nx = cx, ny = cy;       /* (another tile: edge() looks) */
						}
					}
					NEED(nx == cx && ny == cy, "a slice at %u,%u after one until %u,%u", cx, cy, last_x, last_y);
				} else {
					NEED(cx == 0 && cy == 0, "the first slice begins at %u,%u", cx, cy);
				}
				p->segment[p->segments++] = s;
				begun_stream = false;
			} else {
				NEED(s.contexts, "an entry without contexts");
				NEED((r[R(SLICE)] & 0x1ffff) == s.slice, "an entry of another slice");
			}
			x = cx, y = cy;
			if (p->wavefront) {
				NEED(tx0 == 0 && ty0 == 0 && ty1 == cy, "a row %u,%u to %u,%u", tx0, ty0, tx1, ty1);
				if (across == 0) {
					across = tx1 + 1;
					p->column[1] = across;
					p->across = p->down = 1;
				}
				NEED(tx1 + 1 == across, "rows of %u and of %u", across, tx1 + 1);
				down = (mode >> 18 & 1) ? cy + 1 : down;
				NEED((mode >> 17 & 1) == 1, "MODE's last column");
			} else {
				NEED(cx >= tx0 && cx <= tx1 && cy >= ty0 && cy <= ty1, "a block that is not in its tile");
				NEED(edge(p->column, &p->across, 20, tx0, tx1 + 1) && edge(p->line, &p->down, 22, ty0, ty1 + 1),
				    "a tile from %u,%u to %u,%u", tx0, ty0, tx1, ty1);
				if (mode >> 17 & 1) { across = tx1 + 1; }
				if (mode >> 18 & 1) { down = ty1 + 1; }
			}
			going = true;
			waited = ended = kept_row = false;
			break;
		}
		case STATUS: {
			const uint32_t kind = v & 31, wx = v >> 5 & 0x1fff, wy = v >> 18;

			NEED(going, "nothing to wait for");
			if (kind == 5) {
				NEED(p->wavefront && wx == 1 && wy == y && x < 2 && !kept_row, "a pause at %u,%u", wx, wy);
				row_paused = true;
			} else if (kind == 2) {
				NEED(wx == (r[R(TILEEND)] & 0xffff) && wy == r[R(TILEEND)] >> 16, "an end at %u,%u", wx, wy);
				/* (the row below begins with this one's contexts, from after its second block) */
				NEED(!p->wavefront || across <= 2 || kept_row || x >= 2, "a row's end without its pause");
				s.contexts = false;
			} else {
				NEED(kind == 1, "a wait for %u", kind);
				NEED(wx >= (r[R(TILESTART)] & 0xffff) && wx <= (r[R(TILEEND)] & 0xffff) && wy >= y && wy <= r[R(TILEEND)] >> 16 &&
				    (wy > y || wx >= x), "a slice's end at %u,%u", wx, wy);
				last_x = wx, last_y = wy;
				ended = true;
			}
			waited = true;
			going = false;
			break;
		}
		}
#undef NEED
	}
	if (!ended || !waited || p->segments == 0 || last_x + 1 != across || last_y + 1 != down) {
		bad(m, "the list ends at block %u,%u of %ux%u", last_x, last_y, across, down);
		goto out;
	}
	if (p->wavefront) {
		p->line[1] = down;
	}
	ok = true;
out:
	free(list);
	return ok;
}

/* ---- Phase 2 ---- */

static struct frame *
frame_at(struct hevc_model * m, uint64_t luma)
{
	for (unsigned i = 0; i < m->frames; i++) {
		if (m->frame[i].luma == luma) {
			return &m->frame[i];
		}
	}
	return NULL;
}

static void
frame_drop(struct hevc_model * m, struct frame * f)
{
	*f = m->frame[--m->frames];
}

struct references {
	unsigned before, after, lasting;        /* that the picture uses, in this order */
	struct frame * used[16];
	unsigned slot[16];
};

static int
by_poc(const void * a, const void * b)
{
	const struct frame * const * x = a, * const * y = b;

	return (*x)->poc < (*y)->poc ? 1 : -1;
}

/* The references the slices' messages name, each found where its slot says that it is */
static bool
references(struct hevc_model * m, const struct phase1 * p, int32_t poc, struct references * r)
{
	struct frame * all[3][16];
	unsigned count[3] = { 0 };

	memset(r, 0, sizeof(*r));
	for (unsigned i = 0; i < p->segments; i++) {
		const struct segment * s = &p->segment[i];
		const unsigned type = s->message[0] & 3, n = type == 1 ? 0 : (s->message[0] >> 2 & 15) + (s->message[0] >> 6 & 15);
		const uint16_t * at = s->message + 1;

		for (unsigned k = 0; k < n; k++) {
			const unsigned slot = at[0] & 15, kind = at[0] >> 4 & 1 ? 2 : (int16_t) (at[1] - (uint16_t) poc) < 0 ? 0 : 1;
			const uint64_t luma = (uint64_t) m->reg[R(REFERENCE + 16 * slot)] << 6;
			struct frame * f = frame_at(m, luma);
			bool seen = false;

			if (f == NULL) {
				return bad(m, "slot %u (POC %u) is at %#llx, where no picture is", slot, at[1], (unsigned long long) luma);
			}
			if ((uint16_t) f->poc != at[1]) {
				return bad(m, "slot %u is POC %d, not %u", slot, f->poc, at[1]);
			}
			if (m->reg[R(REFERENCE + 16 * slot + 8)] - (luma >> 6) != m->reg[R(OUTCBASE)] - m->reg[R(OUTYBASE)]) {
				return bad(m, "slot %u's chroma is elsewhere", slot);
			}
			for (unsigned j = 0; j < count[kind]; j++) {
				seen = seen || all[kind][j] == f;
			}
			if (!seen) {
				if (count[0] + count[1] + count[2] == 16) {
					return bad(m, "more than 16 references");
				}
				all[kind][count[kind]++] = f;
			}
			at += at[0] >> 5 & 3 ? 8 : 2;
		}
		if (at + 2 != s->message + s->messages) {
			return bad(m, "%u messages, of which %td are used", s->messages, at + 2 - s->message);
		}
	}
	for (unsigned k = 0; k < 2; k++) {
		qsort(all[k], count[k], sizeof(all[k][0]), by_poc);     /* the latest first */
	}
	for (unsigned i = 0; i < count[1] / 2; i++) {
		struct frame * t = all[1][i];
		all[1][i] = all[1][count[1] - 1 - i];
		all[1][count[1] - 1 - i] = t;
	}
	r->before = count[0], r->after = count[1], r->lasting = count[2];
	for (unsigned k = 0, n = 0; k < 3; k++) {
		for (unsigned i = 0; i < count[k]; i++) {
			r->used[n++] = all[k][i];
		}
	}
	return true;
}

static bool
slice(struct hevc_model * m, const struct phase1 * p, unsigned number, int32_t poc, const struct references * r, bool random)
{
	const struct segment * s = &p->segment[number];
	const uint32_t across = p->column[p->across], down = p->line[p->down], address = s->start_y * across + s->start_x;
	const uint32_t bits_over = 6 * ((s->sps0 >> 16 & 15) - 8), config = m->reg[R(CONFIG2)];
	const uint16_t * g = s->message, * end = g + s->messages - 2;
	const unsigned type = 3 - (g[0] & 3), merge = g[0] >> 11 & 7;           /* B, P, I */
	struct out o = { .bits = 0 };
	uint8_t * data;
	unsigned bits = 0;
	bool good;

	if ((g[0] & 3) == 0 || (s->slice >> 12 & 3) != type || (s->slice & 15) != merge || (s->slice >> 4 & 15) != (g[0] >> 2 & 15) ||
	    (s->slice >> 8 & 15) != (g[0] >> 6 & 15)) {
		return bad(m, "slice %u is %#x for phase 1 and %#x for phase 2", number, s->slice, g[0]);
	}
	u(&o, 1, number == 0);
	if (random) {
		u(&o, 1, 0);
	}
	ue(&o, 0);
	while ((1U << bits) < across * down) {
		bits++;
	}
	if (number) {
		u(&o, 1, s->dependent), u(&o, bits, address);
	}
	if (!s->dependent) {
		const bool motion = config >> 19 & 1, off = end[0] >> 8 & 1;
		const int32_t qp = (int32_t) (s->qp - bits_over);
		int kind = context_kind(s->state, qp);
		const int32_t cb = (int32_t) ((uint32_t) end[1] << 27) >> 27, cr = (int32_t) ((uint32_t) end[1] << 22) >> 27;

		if (kind < 0) {
			return bad(m, "slice %u's contexts are not those of QP %d", number, qp);
		}
		ue(&o, type);
		u(&o, 16, (uint32_t) poc & 0xffff);
		{
			/* the references used, and every other picture that is still in memory, so that none is let go */
			struct frame * set[3][20];
			unsigned n[3] = { 0 };
			int32_t from = 0;

			/* (long-term ones in the order in which entries of the lists count them) */
			for (unsigned i = r->before + r->after; i < r->before + r->after + r->lasting; i++) {
				set[2][n[2]++] = r->used[i];
			}
			for (unsigned i = 0; i < m->frames; i++) {
				struct frame * f = &m->frame[i];
				const unsigned k = f->lasting ? 2 : f->poc < poc ? 0 : 1;
				bool there = false;

				for (unsigned j = 0; k == 2 && j < r->lasting; j++) {
					there = there || set[2][j] == f;
				}
				if (!there) {
					set[k][n[k]++] = f;
				}
			}
			qsort(set[0], n[0], sizeof(set[0][0]), by_poc);
			qsort(set[1], n[1], sizeof(set[1][0]), by_poc);
			u(&o, 1, 0);
			ue(&o, n[0]), ue(&o, n[1]);
			for (unsigned k = 0; k < 2; k++) {
				from = 0;
				for (unsigned i = 0; i < n[k]; i++) {
					struct frame * f = set[k][k ? n[1] - 1 - i : i];
					const int32_t d = f->poc - poc;
					bool used = false;

					for (unsigned j = 0; j < r->before + r->after; j++) {
						used = used || r->used[j] == f;
					}
					ue(&o, (uint32_t) (k ? d - from : from - d) - 1), u(&o, 1, used);
					from = d;
				}
			}
			ue(&o, n[2]);
			for (unsigned i = 0; i < n[2]; i++) {
				bool used = false;

				for (unsigned j = r->before + r->after; j < r->before + r->after + r->lasting; j++) {
					used = used || r->used[j] == set[2][i];
				}
				u(&o, 16, (uint32_t) set[2][i]->poc & 0xffff), u(&o, 1, used), u(&o, 1, 0);
			}
		}
		u(&o, 1, motion);
		u(&o, 1, s->slice >> 14 & 1), u(&o, 1, s->slice >> 15 & 1);
		if (type != 2) {
			const unsigned active[2] = { g[0] >> 2 & 15, g[0] >> 6 & 15 }, lists = type == 0 ? 2 : 1, total = r->before + r->after + r->lasting;
			const uint16_t * at = g + 1;
			unsigned entry[2][16], collocated = 16;
			const uint16_t * weight[2][16];
			const bool l0 = g[0] >> 14 & 1;
			const bool weighted = g[1] >> 5 & 3;
			bool past = true;

			/* (one message has 4 bits for a count: 16 would be 0) */
			if (active[0] == 0 || (lists == 2) != (active[1] != 0)) {
				return bad(m, "slice %u has %u and %u references", number, active[0], active[1]);
			}
			for (unsigned l = 0; l < lists; l++) {
				for (unsigned i = 0; i < active[l]; i++) {
					struct frame * f = frame_at(m, (uint64_t) m->reg[R(REFERENCE + 16 * (at[0] & 15))] << 6);
					unsigned k = 0;

					while (k < total && r->used[k] != f) {
						k++;
					}
					past = past && f->poc <= poc;
					if (motion && l == !l0 && f->motion == (uint64_t) m->reg[R(COLBASE)] << 6 && collocated == 16) {
						collocated = i;
					}
					entry[l][i] = l == 0 || k >= r->before + r->after ? k : k < r->before ? k + r->after : k - r->before;
					weight[l][i] = at + 2;
					if (((at[0] >> 5 & 3) != 0) != weighted) {
						return bad(m, "slice %u: weights for some references only", number);
					}
					at += weighted ? 8 : 2;
				}
			}
			if ((g[0] >> 10 & 1) != past) {
				return bad(m, "slice %u: \"all references are earlier\" is %u", number, g[0] >> 10 & 1);
			}
			u(&o, 1, 1), ue(&o, active[0] - 1);
			if (lists == 2) {
				ue(&o, active[1] - 1);
			}
			for (bits = 0; (1U << bits) < total; bits++) {
			}
			for (unsigned l = 0; total > 1 && l < lists; l++) {
				u(&o, 1, 1);
				for (unsigned i = 0; i < active[l]; i++) {
					u(&o, bits, entry[l][i]);
				}
			}
			if (lists == 2) {
				u(&o, 1, s->slice >> 16 & 1);
			}
			if (kind == 0) {
				return bad(m, "slice %u: contexts of an intra slice", number);
			}
			u(&o, 1, kind != (type == 1 ? 1 : 2));
			if (motion) {
				uint32_t token[2] = { 0, 0 };

				if (collocated == 16) {
					return bad(m, "slice %u: the motion at %#x is none of its list's", number, m->reg[R(COLBASE)]);
				}
				if (!m->memory.read(m->memory.opaque, (uint64_t) m->reg[R(COLBASE)] << 6, token, 8) || token[0] != 0x4e4f544d ||
				    (uint16_t) token[1] != g[(l0 ? 1 : 1 + active[0] * (weighted ? 8 : 2)) + collocated * (weighted ? 8 : 2) + 1]) {
					return bad(m, "slice %u: other motion in memory than the collocated picture's", number);
				}
				if (lists == 2) {
					u(&o, 1, l0);
				}
				if (active[!l0] > 1) {
					ue(&o, collocated);
				}
			}
			if (weighted) {
				const unsigned luma = weight[0][0][0] & 7, chroma = weight[0][0][2] & 7;

				ue(&o, luma), se(&o, (int32_t) chroma - (int32_t) luma);
				for (unsigned l = 0; l < lists; l++) {
					for (unsigned i = 0; i < active[l]; i++) { u(&o, 1, 1); }
					for (unsigned i = 0; i < active[l]; i++) { u(&o, 1, 1); }
					for (unsigned i = 0; i < active[l]; i++) {
						const uint16_t * w = weight[l][i];

						se(&o, ((int32_t) ((uint32_t) w[0] << 20) >> 23) - (1 << luma)), se(&o, (int8_t) w[1]);
						for (unsigned c = 0; c < 2; c++) {
							const int32_t k = (int32_t) ((uint32_t) w[2 + 2 * c] << 20) >> 23;

							/* (9 bits: a weight of 256 to 383 reads as less than -128) */
							const int32_t real = k < -128 + (1 << chroma) && k + 512 <= 127 + (1 << chroma) ? k + 512 : k;

							se(&o, real - (1 << chroma)), se(&o, (int8_t) w[3 + 2 * c] - 128 + (128 * real >> chroma));
						}
					}
				}
			}
			ue(&o, 5 - merge);
		} else if (kind != 0) {
			return bad(m, "slice %u: an intra slice without its contexts", number);
		}
		se(&o, qp - 26);
		se(&o, cb), se(&o, cr);
		if ((((int32_t) (config << 6) >> 27) + cb & 255) != (s->pps >> 8 & 255) || (((int32_t) (config << 1) >> 27) + cr & 255) != (s->pps >> 16 & 255)) {
			return bad(m, "slice %u: chroma's QPs differ between the phases", number);
		}
		u(&o, 1, 1), u(&o, 1, off);
		if (!off) {
			se(&o, (int32_t) ((uint32_t) end[0] << 28) >> 28), se(&o, (int32_t) ((uint32_t) end[0] << 24) >> 28);
		}
		if ((s->slice >> 14 & 3) || !off) {
			u(&o, 1, end[0] >> 9 & 1);
		}
	}
	if (p->across * p->down > 1 || p->wavefront) {
		ue(&o, 0);                      /* (libavcodec finds the entries by itself) */
	}
	data = malloc(s->bytes);
	good = m->memory.read(m->memory.opaque, ((uint64_t) s->base << 6) + (s->control & 63), data, s->bytes);
	if (good) {
		nal(m, random ? 21 : 1, &o, data, s->bytes);
	}
	free(data);
	return good || bad(m, "slice %u's bytes are not in memory", number);
}

static void
on_log(void * context, int level, const char * format, va_list ap)
{
	(void) context;
	if (level <= AV_LOG_ERROR && logging) {
		logging->log_faults++;
		if (logging->faults < 40) {
			fputs("hevc: libavcodec: ", stderr);
			vfprintf(stderr, format, ap);
		}
	}
}

static bool
columns(struct hevc_model * m, const AVFrame * f, bool ten)
{
	const uint32_t w = (uint32_t) f->width, h = (uint32_t) f->height, wide = ten ? 96 : 128;

	for (unsigned plane = 0; plane < 2; plane++) {
		const uint64_t base = (uint64_t) m->reg[R(plane ? OUTCBASE : OUTYBASE)] << 6, stride = (uint64_t) m->reg[R(plane ? OUTCSTRIDE : OUTYSTRIDE)] << 6;
		const uint32_t rows = h >> plane;

		if (stride < rows * 128ULL) {
			return bad(m, "columns of %llu bytes for %u rows", (unsigned long long) stride, rows);
		}
		for (uint32_t x = 0; x < w; x += wide) {
			uint8_t * column = calloc(rows, 128);
			const uint32_t n = w - x < wide ? w - x : wide;
			bool ok;

			for (uint32_t y = 0; y < rows; y++) {
				uint8_t * to = column + y * 128;

				for (uint32_t i = 0; i < n; i++) {
					const unsigned c = plane ? 1 + i % 2 : 0;
					const uint8_t * from = f->data[c] + y * f->linesize[c];
					const uint32_t at = plane ? (x + i) / 2 : x + i;

					if (!ten) {
						to[i] = from[at];
					} else {
						uint32_t word;

						memcpy(&word, to + i / 3 * 4, 4);
						word |= (uint32_t) (from[2 * at] | from[2 * at + 1] << 8) << 10 * (i % 3);
						memcpy(to + i / 3 * 4, &word, 4);
					}
				}
			}
			ok = m->memory.write(m->memory.opaque, base + x / wide * stride, column, rows * 128UL);
			free(column);
			if (!ok) {
				return bad(m, "the picture's column %u is not in memory", x / wide);
			}
		}
	}
	return true;
}

static bool
phase2(struct hevc_model * m)
{
	const uint32_t * r = m->reg, config = r[R(CONFIG2)];
	const int32_t poc = (int32_t) r[R(CURRPOC)];
	const uint64_t luma = (uint64_t) r[R(OUTYBASE)] << 6, motion = (uint64_t) r[R(MVBASE)] << 6;
	struct phase1 * p = NULL;
	struct references refs;
	uint32_t token[2] = { 0, 0 };
	struct frame * f;
	bool intra = true, key = true, back = false, begins, weighted = false, weighted_both = false, ok = false;
	size_t sets;
	AVPacket * packet;
	AVFrame * picture;
	int e, faults = m->log_faults;

	if (!m->memory.read(m->memory.opaque, (uint64_t) r[R(PURBASE)] << 6, &token[0], 4) ||
	    !m->memory.read(m->memory.opaque, (uint64_t) r[R(COEFFRBASE)] << 6, &token[1], 4)) {
		return bad(m, "phase 1's results are not in memory");
	}
	for (unsigned i = 0; i < 4; i++) {
		if (m->run[i].token != 0 && m->run[i].token == token[0] && m->run[i].token == token[1]) {
			p = &m->run[i];
		}
	}
	if (p == NULL) {
		return bad(m, "phase 2 without a phase 1 that was good");
	}
	p->token = 0;
	{
		const struct segment * s = &p->segment[0];
		const uint32_t side = s->sps0 >> 4 & 15, w = r[R(FRAMESIZE)] & 0xffff, h = r[R(FRAMESIZE)] >> 16;
		const uint32_t across = p->column[p->across], down = p->line[p->down];
		const unsigned bits = s->sps0 >> 16 & 15;

		if ((w + (1U << side) - 1) >> side != across || (h + (1U << side) - 1) >> side != down || r[R(NUMROWS)] != down) {
			return bad(m, "%ux%u pixels in %ux%u blocks of %u, %u rows", w, h, across, down, 1U << side, r[R(NUMROWS)]);
		}
		if ((config & 15) != bits || (config >> 4 & 15) != bits || (config >> 8 & 3) != (bits > 8 ? 3 : 0) || (config >> 10 & 7) != side ||
		    (config >> 14 & 1) != (s->sps1 >> 21 & 1)) {
			return bad(m, "CONFIG2 %#x does not go with SPS0 %#x, SPS1 %#x", config, s->sps0, s->sps1);
		}
		if (((uint64_t) r[R(MVSTRIDE)] << 6) < w || ((config >> 15 & 1) && motion == 0) || ((config >> 19 & 1) && r[R(COLSTRIDE)] != r[R(MVSTRIDE)])) {
			return bad(m, "motion: stride %u, at %#llx", r[R(MVSTRIDE)] << 6, (unsigned long long) motion);
		}
		if ((s->sps1 >> 20 & 1) != p->has_factors) {
			return bad(m, "scaling lists on without factors, or factors without them");
		}
	}
	/* the last picture's places are this one's now */
	f = frame_at(m, luma);
	if (f != NULL) {
		frame_drop(m, f);
	}
	for (unsigned i = 0; i < p->segments; i++) {
		const unsigned kind = p->segment[i].message[0] & 3;

		intra = intra && kind == 1;
		if (kind != 1 && (p->segment[i].message[1] >> 5 & 3)) {
			*(kind == 2 ? &weighted : &weighted_both) = true;
		}
	}
	/*
	 * A sequence begins with a picture of its own whose order count begins again, or that has another size. So does what
	 * comes after a seek back: a picture without any reference (all slots are itself), a key frame, comes after all those
	 * before it, or they are of something else. (libavcodec, not the hardware, would mind the same numbers again.)
	 */
	for (unsigned i = 0; i < 16; i++) {
		key = key && r[R(REFERENCE + 16 * i)] == r[R(OUTYBASE)];
	}
	for (unsigned i = 0; i < m->frames; i++) {
		back = back || m->frame[i].poc >= poc;
	}
	begins = m->codec == NULL || (intra && (poc == 0 || m->frames == 0 || r[R(FRAMESIZE)] != m->size || (key && back)));
	m->size = r[R(FRAMESIZE)];
	if (begins) {
		m->frames = 0;
	}
	for (unsigned i = 0; i < m->frames; i++) {
		if (m->frame[i].poc == poc) {
			frame_drop(m, &m->frame[i]);
			break;
		}
	}
	/*
	 * libavcodec holds 16 pictures, no more than 15 of them earlier: which ones the film still needs is not known here, so
	 * the one goes that was not used for the longest time.
	 */
	for (;;) {
		struct frame * oldest = NULL;
		unsigned before = 0;

		for (unsigned i = 0; i < m->frames; i++) {
			before += !m->frame[i].lasting && m->frame[i].poc < poc;
			oldest = oldest == NULL || m->frame[i].age < oldest->age ? &m->frame[i] : oldest;
		}
		if (m->frames <= 16 && before <= 15) {
			break;
		}
		frame_drop(m, oldest);
	}
	if (!references(m, p, poc, &refs)) {
		return false;
	}
	for (unsigned i = 0; i < refs.before + refs.after + refs.lasting; i++) {
		refs.used[i]->age = m->pictures;
	}
	if (begins && !intra) {
		return bad(m, "a film that does not begin with a whole picture");
	}
	for (unsigned i = refs.before + refs.after; i < refs.before + refs.after + refs.lasting; i++) {
		refs.used[i]->lasting = true;
	}
	if (m->codec == NULL) {
		m->codec = avcodec_alloc_context3(avcodec_find_decoder(AV_CODEC_ID_HEVC));
		m->codec->thread_count = 1;
		m->codec->err_recognition = AV_EF_EXPLODE | AV_EF_BITSTREAM | AV_EF_BUFFER;
		av_log_set_callback(on_log);
		if (avcodec_open2(m->codec, NULL, NULL) < 0) {
			return bad(m, "libavcodec has no HEVC decoder");
		}
	}
	m->packet_size = 0;
	if (begins) {
		avcodec_flush_buffers(m->codec);        /* (it would mind the same order counts again) */
	}
	sets = m->packet_size;
	vps(m);
	sps(m, &p->segment[0]);
	if (!pps(m, p, weighted, weighted_both)) {
		return false;
	}
	if (!begins && m->sets_size == m->packet_size - sets && memcmp(m->sets, m->packet + sets, m->sets_size) == 0) {
		m->packet_size = sets;          /* the same as before */
	} else {
		m->sets_size = m->packet_size - sets;
		m->sets = realloc(m->sets, m->sets_size);
		memcpy(m->sets, m->packet + sets, m->sets_size);
	}
	for (unsigned i = 0; i < p->segments; i++) {
		if (!slice(m, p, i, poc, &refs, begins)) {
			return false;
		}
	}
	memset(m->packet + m->packet_size, 0, 64);
	packet = av_packet_alloc();
	picture = av_frame_alloc();
	packet->data = m->packet;
	packet->size = (int) m->packet_size;
	logging = m;
	e = avcodec_send_packet(m->codec, packet);
	if (e < 0) {
		bad(m, "the slices do not decode: %s", av_err2str(e));
	} else if ((e = avcodec_receive_frame(m->codec, picture)) < 0) {
		bad(m, "no picture came: %s", av_err2str(e));
	} else if (m->log_faults != faults || picture->decode_error_flags || (picture->flags & AV_FRAME_FLAG_CORRUPT)) {
		bad(m, "libavcodec found faults in it");
	} else if (picture->format != ((config & 15) == 8 ? AV_PIX_FMT_YUV420P : AV_PIX_FMT_YUV420P10LE) ||
	    picture->width != (int) (r[R(FRAMESIZE)] & 0xffff) || picture->height != (int) (r[R(FRAMESIZE)] >> 16)) {
		bad(m, "%dx%d %s", picture->width, picture->height, av_get_pix_fmt_name(picture->format));
	} else {
		ok = columns(m, picture, (config & 15) == 10);
	}
	if (ok && avcodec_receive_frame(m->codec, picture) >= 0) {
		ok = bad(m, "two pictures came");
	}
	logging = NULL;
	av_frame_free(&picture);
	av_packet_free(&packet);
	if (ok) {
		m->frame[m->frames++] = (struct frame) { .luma = luma, .motion = config >> 15 & 1 ? motion : 0, .poc = poc, .age = m->pictures };
		if (config >> 15 & 1) {
			const uint32_t mark[2] = { 0x4e4f544d, (uint32_t) poc };

			ok = m->memory.write(m->memory.opaque, motion, mark, 8) || bad(m, "motion's memory is none");
		}
	}
	return ok;
}

/* ---- The device ---- */

struct hevc_model *
hevc_model_new(const struct hevc_model_memory * memory)
{
	struct hevc_model * m = calloc(1, sizeof(*m));

	m->memory = *memory;
	m->token = 0x48455643;
	return m;
}

unsigned
hevc_model_faults(const struct hevc_model * m)
{
	return m->faults;
}

uint32_t
hevc_model_read(struct hevc_model * m, uint32_t address)
{
	return address / 4 < REGISTERS ? m->reg[R(address)] : 0;
}

int
hevc_model_write(struct hevc_model * m, uint32_t address, uint32_t value)
{
	uint32_t * r = m->reg;

	if (address / 4 >= REGISTERS || (address & 3)) {
		bad(m, "a write to %#x", address);
		return HEVC_MODEL_IDLE;
	}
	r[R(address)] = value;
	if (address == CFBASE) {
		struct phase1 * p = &m->run[m->next_run];
		const char * small = getenv("RPX_HEVC_SMALL");
		const uint32_t count = r[R(CFNUM)], least = small ? (uint32_t) atoi(small) << 20 : 0;
		uint32_t done = 0;

		r[R(STATUS)] = 0;
		if (count == 0 || count > 1 << 20) {
			bad(m, "a list of %u commands", count);
		} else if (phase1(m, p, count, &done)) {
			const uint32_t rows = p->line[p->down], token = ++m->token;

			r[R(STATUS)] = 0;
			if ((r[R(COEFFWSTRIDE)] << 6) * rows < least / 64 * 63) {
				r[R(STATUS)] |= 8;
			}
			if ((r[R(PUWSTRIDE)] << 6) * rows < least / 64 * 63) {
				r[R(STATUS)] |= 16;
			}
			if (r[R(STATUS)]) {
				done = count / 2;
			} else if (r[R(PUWSTRIDE)] == 0 || r[R(COEFFWSTRIDE)] == 0 ||
			    !m->memory.write(m->memory.opaque, (uint64_t) r[R(PUWBASE)] << 6, &token, 4) ||
			    !m->memory.write(m->memory.opaque, (uint64_t) r[R(COEFFWBASE)] << 6, &token, 4)) {
				bad(m, "no memory for phase 1's results");
				done = 0;
			} else {
				p->token = token;
				m->next_run = (m->next_run + 1) % 4;
			}
		}
		r[R(CFSTATUS)] = done;
		return HEVC_MODEL_PHASE1;
	}
	if (address == NUMROWS) {
		const char * broken = getenv("RPX_HEVC_BROKEN");
		uint32_t word = 0x12345678;

		(void) phase2(m);
		m->pictures++;
		if (broken && strcmp(broken, "wrong") == 0) {
			(void) m->memory.write(m->memory.opaque, ((uint64_t) r[R(OUTYBASE)] << 6) + 40 * 128, &word, 4);
		}
		return broken && (strcmp(broken, "dead") == 0 || (strcmp(broken, "dies") == 0 && m->pictures > 60)) ? HEVC_MODEL_IDLE : HEVC_MODEL_PHASE2;
	}
	return HEVC_MODEL_IDLE;
}
