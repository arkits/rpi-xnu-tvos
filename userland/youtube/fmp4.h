/*
 * Fragmented MP4 as Media Source Extensions append it (the ISO BMFF byte stream format), in pieces of any size: tells of the
 * track's description as soon as its moov is there, and of each sample as soon as its bytes are. One track, the first of
 * video or sound. Plain C, no Apple headers, so that tests/fmp4.c can run it alone.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

struct fmp4_track {
	uint32_t id, timescale, codec;          /* codec: 'avc1', 'mp4a'... */
	bool video;
	uint32_t width, height, channels, rate;
	const uint8_t *config;                  /* avcC or hvcC without its header; for sound the ES descriptor in esds */
	uint32_t config_size, config_type;      /* 'avcC', 'hvcC', 'esds' */
	int64_t shift;                          /* the edit list: added to each time, in the timescale */
	double duration;                        /* seconds; 0: not said */
};

struct fmp4_sample {
	double pts, dts, duration;
	uint32_t size;
	uint64_t at;                            /* where, in the stream */
	bool sync;
};

struct fmp4 {
	/* what the caller gave and tells */
	void *context;
	void (*track)(void *context, const struct fmp4_track *t);
	/* n samples in decoding order; bytes: those of the stream from samples[0].at on, all of them there */
	void (*samples)(void *context, const struct fmp4_sample *s, unsigned n, const uint8_t *bytes);

	uint8_t *buf;
	size_t len, room;
	uint64_t base;                          /* where buf begins in the stream */
	struct fmp4_track t;
	uint32_t trex_duration, trex_size, trex_flags;
	struct fmp4_sample *list;               /* of the last moof */
	unsigned count, list_room, told;
	uint64_t skip_to;                       /* inside an mdat: its end */
	const char *error;
};

#define FMP4_TYPE(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))

static inline uint32_t f4_16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static inline uint32_t f4_32(const uint8_t *p) { return f4_16(p) << 16 | f4_16(p + 2); }
static inline uint64_t f4_64(const uint8_t *p) { return (uint64_t)f4_32(p) << 32 | f4_32(p + 4); }

struct f4_box { uint32_t type; const uint8_t *p, *end; };

/* The next box in [*at, end): false at the end, or if it is not whole. */
static bool
f4_next(const uint8_t **at, const uint8_t *end, struct f4_box *b)
{
	const uint8_t *p = *at;
	uint64_t size, head = 8;

	if (end - p < 8) {
		return false;
	}
	size = f4_32(p);
	if (size == 1) {
		if (end - p < 16) {
			return false;
		}
		size = f4_64(p + 8);
		head = 16;
	} else if (size == 0) {
		size = (uint64_t)(end - p);
	}
	if (size < head || size > (uint64_t)(end - p)) {
		return false;
	}
	b->type = f4_32(p + 4);
	b->p = p + head;
	b->end = p + size;
	*at = b->end;
	return true;
}

static bool
f4_find(struct f4_box in, uint32_t type, struct f4_box *b)
{
	const uint8_t *at = in.p;

	while (f4_next(&at, in.end, b)) {
		if (b->type == type) {
			return true;
		}
	}
	return false;
}
#define F4_LEFT(b, n) ((b).end - (b).p >= (ptrdiff_t)(n))

static bool
f4_entry(struct fmp4_track *t, struct f4_box stsd)
{
	struct f4_box e, c;
	const uint8_t *at = stsd.p + 8;

	if (!F4_LEFT(stsd, 16) || !f4_next(&at, stsd.end, &e)) {
		return false;
	}
	t->codec = e.type;
	if (t->video) {
		if (!F4_LEFT(e, 78)) {
			return false;
		}
		t->width = f4_16(e.p + 24);
		t->height = f4_16(e.p + 26);
		e.p += 78;
		if (!f4_find(e, FMP4_TYPE('a', 'v', 'c', 'C'), &c) && !f4_find(e, FMP4_TYPE('h', 'v', 'c', 'C'), &c)) {
			return false;
		}
	} else {
		if (!F4_LEFT(e, 28) || f4_16(e.p + 8) != 0) {
			return false;
		}
		t->channels = f4_16(e.p + 16);
		t->rate = f4_32(e.p + 24) >> 16;
		e.p += 28;
		if (!f4_find(e, FMP4_TYPE('e', 's', 'd', 's'), &c) || !F4_LEFT(c, 5)) {
			return false;
		}
		c.p += 4;
	}
	t->config = c.p;
	t->config_size = (uint32_t)(c.end - c.p);
	t->config_type = c.type;
	return true;
}

static bool
f4_moov(struct fmp4 *f, struct f4_box moov)
{
	struct f4_box b, x, y, z;
	const uint8_t *at = moov.p;
	uint32_t movie_scale = 0;
	double movie = 0;
	bool have = false;

	bzero(&f->t, sizeof(f->t));
	if (f4_find(moov, FMP4_TYPE('m', 'v', 'h', 'd'), &b) && F4_LEFT(b, 32)) {
		movie_scale = f4_32(b.p + (b.p[0] ? 20 : 12));
		movie = b.p[0] ? (double)f4_64(b.p + 24) : (double)f4_32(b.p + 16);
	}
	while (!have && f4_next(&at, moov.end, &b)) {
		struct fmp4_track t = { 0 };

		if (b.type != FMP4_TYPE('t', 'r', 'a', 'k') || !f4_find(b, FMP4_TYPE('m', 'd', 'i', 'a'), &x) ||
		    !f4_find(x, FMP4_TYPE('h', 'd', 'l', 'r'), &y) || !F4_LEFT(y, 12)) {
			continue;
		}
		uint32_t kind = f4_32(y.p + 8);
		if (kind != FMP4_TYPE('v', 'i', 'd', 'e') && kind != FMP4_TYPE('s', 'o', 'u', 'n')) {
			continue;
		}
		t.video = kind == FMP4_TYPE('v', 'i', 'd', 'e');
		if (!f4_find(b, FMP4_TYPE('t', 'k', 'h', 'd'), &y) || !F4_LEFT(y, 24)) {
			continue;
		}
		t.id = f4_32(y.p + (y.p[0] ? 20 : 12));
		if (!f4_find(x, FMP4_TYPE('m', 'd', 'h', 'd'), &y) || !F4_LEFT(y, 24)) {
			continue;
		}
		t.timescale = f4_32(y.p + (y.p[0] ? 20 : 12));
		if (t.timescale == 0 || !f4_find(x, FMP4_TYPE('m', 'i', 'n', 'f'), &y) ||
		    !f4_find(y, FMP4_TYPE('s', 't', 'b', 'l'), &z) || !f4_find(z, FMP4_TYPE('s', 't', 's', 'd'), &y) ||
		    !f4_entry(&t, y)) {
			continue;
		}
		/* the edit list: an empty edit puts the track later, the first real one says where it begins */
		if (f4_find(b, FMP4_TYPE('e', 'd', 't', 's'), &x) && f4_find(x, FMP4_TYPE('e', 'l', 's', 't'), &y) && F4_LEFT(y, 8)) {
			unsigned wide = y.p[0], n = f4_32(y.p + 4), each = wide ? 20 : 12;
			const uint8_t *p = y.p + 8;

			for (; n != 0 && y.end - p >= each; n--, p += each) {
				uint64_t length = wide ? f4_64(p) : f4_32(p);
				int64_t from = wide ? (int64_t)f4_64(p + 8) : (int32_t)f4_32(p + 4);

				if (from >= 0) {
					t.shift -= from;
					break;
				}
				t.shift += movie_scale ? (int64_t)(length * t.timescale / movie_scale) : 0;
			}
		}
		f->t = t;
		have = true;
	}
	if (!have) {
		f->error = "no track of a kind known here";
		return false;
	}
	f->trex_duration = f->trex_size = f->trex_flags = 0;
	if (f4_find(moov, FMP4_TYPE('m', 'v', 'e', 'x'), &x)) {
		if (f4_find(x, FMP4_TYPE('m', 'e', 'h', 'd'), &y) && F4_LEFT(y, 8) && (!y.p[0] || F4_LEFT(y, 12))) {
			movie = y.p[0] ? (double)f4_64(y.p + 4) : (double)f4_32(y.p + 4);
		}
		for (at = x.p; f4_next(&at, x.end, &y);) {
			if (y.type == FMP4_TYPE('t', 'r', 'e', 'x') && F4_LEFT(y, 24) && f4_32(y.p + 4) == f->t.id) {
				f->trex_duration = f4_32(y.p + 12);
				f->trex_size = f4_32(y.p + 16);
				f->trex_flags = f4_32(y.p + 20);
			}
		}
	}
	f->t.duration = movie_scale ? movie / movie_scale : 0;
	f->track(f->context, &f->t);
	f->t.config = NULL;     /* (it was in the buffer) */
	return true;
}

/* moof, which begins at `start` in the stream: its samples, whose bytes come later */
static bool
f4_moof(struct fmp4 *f, struct f4_box moof, uint64_t start)
{
	struct f4_box traf, b;
	const uint8_t *at = moof.p;

	f->count = f->told = 0;
	if (f->t.timescale == 0) {
		f->error = "a fragment before any description";
		return false;
	}
	while (f4_next(&at, moof.end, &traf)) {
		if (traf.type != FMP4_TYPE('t', 'r', 'a', 'f') || !f4_find(traf, FMP4_TYPE('t', 'f', 'h', 'd'), &b) || !F4_LEFT(b, 8) ||
		    f4_32(b.p + 4) != f->t.id) {
			continue;
		}
		uint32_t has = f4_32(b.p) & 0xffffff, duration = f->trex_duration, size = f->trex_size, flags = f->trex_flags;
		uint64_t base = start, data;
		int64_t dts = 0;
		const uint8_t *p = b.p + 8;
		unsigned need = (has & 1 ? 8 : 0) + (has & 2 ? 4 : 0) + (has & 8 ? 4 : 0) + (has & 16 ? 4 : 0) + (has & 32 ? 4 : 0);

		if (b.end - p < need) {
			goto bad;
		}
		if (has & 1) { base = f4_64(p); p += 8; }
		if (has & 2) { p += 4; }
		if (has & 8) { duration = f4_32(p); p += 4; }
		if (has & 16) { size = f4_32(p); p += 4; }
		if (has & 32) { flags = f4_32(p); }
		if (f4_find(traf, FMP4_TYPE('t', 'f', 'd', 't'), &b) && F4_LEFT(b, 8) && (!b.p[0] || F4_LEFT(b, 12))) {
			dts = b.p[0] ? (int64_t)f4_64(b.p + 4) : f4_32(b.p + 4);
		}
		data = base;
		const uint8_t *in = traf.p;
		while (f4_next(&in, traf.end, &b)) {
			if (b.type != FMP4_TYPE('t', 'r', 'u', 'n')) {
				continue;
			}
			if (!F4_LEFT(b, 8)) {
				goto bad;
			}
			uint32_t w = f4_32(b.p), n = f4_32(b.p + 4), first = flags;
			unsigned each = (w & 0x100 ? 4 : 0) + (w & 0x200 ? 4 : 0) + (w & 0x400 ? 4 : 0) + (w & 0x800 ? 4 : 0);

			p = b.p + 8;
			if (b.end - p < (w & 1 ? 4 : 0) + (w & 4 ? 4 : 0)) {
				goto bad;
			}
			if (w & 1) { data = base + (uint64_t)(int64_t)(int32_t)f4_32(p); p += 4; }
			if (w & 4) { first = f4_32(p); p += 4; }
			if (n > 100000 || (uint64_t)(b.end - p) < (uint64_t)n * each) {
				goto bad;
			}
			if (f->count + n > f->list_room) {
				f->list_room = f->count + n;
				f->list = realloc(f->list, f->list_room * sizeof(f->list[0]));
			}
			for (uint32_t i = 0; i < n; i++) {
				uint32_t d = duration, s = size, fl = w & 4 && i == 0 ? first : flags;
				int64_t late = 0;

				if (w & 0x100) { d = f4_32(p); p += 4; }
				if (w & 0x200) { s = f4_32(p); p += 4; }
				if (w & 0x400) { fl = f4_32(p); p += 4; }
				if (w & 0x800) { late = b.p[0] ? (int32_t)f4_32(p) : f4_32(p); p += 4; }
				f->list[f->count++] = (struct fmp4_sample){
					.pts = (double)(dts + late + f->t.shift) / f->t.timescale,
					.dts = (double)(dts + f->t.shift) / f->t.timescale,
					.duration = (double)d / f->t.timescale, .size = s, .at = data,
					.sync = !f->t.video || !(fl & 0x10000),
				};
				dts += d;
				data += s;
			}
		}
	}
	return true;
bad:
	f->error = "a fragment that makes no sense";
	return false;
}

/* The samples whose bytes are all there. */
static bool
f4_tell(struct fmp4 *f)
{
	uint64_t have = f->base + f->len;

	while (f->told < f->count) {
		struct fmp4_sample *s = &f->list[f->told];
		unsigned n = 0;
		uint64_t at = s->at;

		if (at < f->base) {
			f->error = "a sample from what is gone";
			return false;
		}
		while (f->told + n < f->count && s[n].at == at && at + s[n].size <= have) {
			at += s[n++].size;
		}
		if (n == 0) {
			break;
		}
		f->samples(f->context, s, n, f->buf + (s->at - f->base));
		f->told += n;
	}
	return true;
}

/* What is no box: false, and f->error says why. */
static bool
fmp4_append(struct fmp4 *f, const uint8_t *data, size_t n)
{
	size_t at = 0;

	if (f->len + n > f->room) {
		f->room = (f->len + n) * 3 / 2;
		f->buf = realloc(f->buf, f->room);
	}
	memcpy(f->buf + f->len, data, n);
	f->len += n;
	for (;;) {
		uint64_t here = f->base + at;

		if (f->skip_to != 0) {
			if (f->told < f->count && !f4_tell(f)) {
				return false;
			}
			/* what no sample still waits for can go */
			uint64_t have = f->base + f->len, until = f->skip_to < have ? f->skip_to : have;
			if (f->told < f->count && f->list[f->told].at < until) {
				until = f->list[f->told].at;
			}
			at = until > here ? (size_t)(until - f->base) : at;
			if (f->base + at < f->skip_to) {
				break;
			}
			f->skip_to = 0;
			continue;
		}
		size_t left = f->len - at;
		if (left < 8) {
			break;
		}
		uint64_t size = f4_32(f->buf + at), head = 8;
		uint32_t type = f4_32(f->buf + at + 4);
		if (size == 1) {
			if (left < 16) {
				break;
			}
			size = f4_64(f->buf + at + 8);
			head = 16;
		}
		if (size < head) {
			f->error = "not an MP4 fragment";
			return false;
		}
		if (type == FMP4_TYPE('m', 'd', 'a', 't')) {
			f->skip_to = here + size;
			at += head;
			continue;
		}
		if (size > 64 << 20) {
			f->error = "a box too large";
			return false;
		}
		if (left < size) {
			break;
		}
		struct f4_box b = { type, f->buf + at + head, f->buf + at + size };
		if (type == FMP4_TYPE('m', 'o', 'o', 'v') && !f4_moov(f, b)) {
			return false;
		}
		if (type == FMP4_TYPE('m', 'o', 'o', 'f') && !f4_moof(f, b, here)) {
			return false;
		}
		at += size;
	}
	memmove(f->buf, f->buf + at, f->len - at);
	f->len -= at;
	f->base += at;
	return true;
}

/* SourceBuffer.abort(): what is only half there is forgotten; the description stays. */
static void
fmp4_reset(struct fmp4 *f)
{
	f->base += f->len;
	f->len = 0;
	f->count = f->told = 0;
	f->skip_to = 0;
	f->error = NULL;
}

static void
fmp4_free(struct fmp4 *f)
{
	free(f->buf);
	free(f->list);
	f->buf = NULL;
	f->list = NULL;
	f->len = f->room = 0;
	f->count = f->list_room = 0;
}
