/*
 * A film through all of the hardware decoder's software on the Mac: hevc.c's command list, the kernel's check of it and its
 * register writes (BCM2711HEVC.h), and the model of the hardware (model.c). Every picture must be libavcodec's own, and have
 * the hash that the film says it has, if it does.
 *
 * test [-v] [-s N [-b]] FILM...    -s: a seek (to the first random access point after packet N) instead of from the start;
 * -b: a seek back: the whole film, then from there again as a player does it, with a new session but the same hardware
 */
#include "model.h"
#include "../../userland/hevc/hevc.h"
#include "../../src/xnu-on-pi/xnu/iokit/Kernel/BCM2711HEVC.h"
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/adler32.h>
#include <libavutil/md5.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

enum { RAM = 1 << 30, BASE = 0x01000000 };      /* the memory's size, and where in it the first piece is */

static uint8_t * ram;
static bool wordy;
static unsigned retries;

static bool
ram_read(void * o, uint64_t a, void * to, size_t n)
{
	(void) o;
	return a >= BASE && a + n <= RAM && memcpy(to, ram + a, n);
}

static bool
ram_write(void * o, uint64_t a, const void * from, size_t n)
{
	(void) o;
	return a >= BASE && a + n <= RAM && memcpy(ram + a, from, n);
}

static uint64_t
take(uint64_t * next, uint64_t n)
{
	const uint64_t at = *next;

	*next = (at + n + 0xffff) & ~0xffffULL;
	if (*next > RAM) {
		fprintf(stderr, "the test's memory is too small\n");
		exit(2);
	}
	return at;
}

static int phase;

static void
reg(void * m, uint32_t a, uint32_t v)
{
	const int e = hevc_model_write(m, a, v);

	phase = e ? e : phase;
}

/* A plane pair's sum, over all of the picture that is decoded */
static uint32_t
sum_of(const AVFrame * f)
{
	const unsigned bytes = f->format == AV_PIX_FMT_YUV420P ? 1 : 2;
	uint32_t a = 1;

	for (unsigned p = 0; p < 3; p++) {
		for (int y = 0; y < f->height >> (p > 0); y++) {
			a = (uint32_t) av_adler32_update(a, f->data[p] + y * f->linesize[p], (size_t) (f->width >> (p > 0)) * bytes);
		}
	}
	return a;
}

/*
 * The same of the hardware's columns; and RIGHT or not by HASH, a message in the stream (H.265, D.3.19): its kind, then for
 * each plane an MD5, a CRC or a sum
 */
static uint32_t
sum_of_columns(const uint8_t * frame, const struct hevc_layout * l, const uint8_t * hash, bool * right)
{
	uint8_t row[8192];
	uint32_t a = 1;
	struct AVMD5 * md5 = av_md5_alloc();

	for (unsigned p = 0; p < 3; p++) {
		const uint32_t w = l->width >> (p > 0), h = l->height >> (p > 0), bytes = l->bits == 8 ? 1 : 2;
		const unsigned kind = hash ? hash[0] : 9, size = kind == 0 ? 16 : kind == 1 ? 2 : 4;
		uint32_t crc = 0xffff, total = 0;
		uint8_t is[16];

		av_md5_init(md5);
		for (uint32_t y = 0; y < h; y++) {
			for (uint32_t x = 0; x < w; x++) {
				const uint32_t at = p ? 2 * x + p - 1 : x, wide = l->bits == 8 ? 128 : 96;
				const uint8_t * line = frame + at / wide * l->column + (y + (p ? l->rows : 0)) * 128;

				if (l->bits == 8) {
					row[x] = line[at % 128];
				} else {
					uint32_t word;
					uint16_t v;

					memcpy(&word, line + at % 96 / 3 * 4, 4);
					v = word >> 10 * (at % 96 % 3) & 1023;
					memcpy(row + 2 * x, &v, 2);
				}
			}
			a = (uint32_t) av_adler32_update(a, row, w * bytes);
			if (kind == 0) {
				av_md5_update(md5, row, w * bytes);
			}
			for (uint32_t i = 0; (kind == 1 || kind == 2) && i < w * bytes; i++) {
				const uint32_t x = i / bytes;

				if (kind == 2) {
					total += row[i] ^ ((x & 255) ^ (y & 255) ^ x >> 8 ^ y >> 8);
				}
				for (unsigned bit = 8; kind == 1 && bit-- > 0;) {
					crc = (crc << 1 | (row[i] >> bit & 1)) ^ (crc >> 15 & 1) * 0x11021;
				}
			}
		}
		for (unsigned bit = 0; bit < 16; bit++) {
			crc = crc << 1 ^ (crc >> 15 & 1) * 0x11021;
		}
		if (kind == 0) {
			av_md5_final(md5, is);
		} else if (kind == 1) {
			is[0] = (uint8_t) (crc >> 8), is[1] = (uint8_t) crc;
		} else {
			is[0] = (uint8_t) (total >> 24), is[1] = (uint8_t) (total >> 16), is[2] = (uint8_t) (total >> 8), is[3] = (uint8_t) total;
		}
		if (kind <= 2 && memcmp(is, hash + 1 + p * size, size) != 0) {
			*right = false;
		}
	}
	av_free(md5);
	return a;
}

/* The hash message in a packet, into HASH without its emulation prevention bytes */
static bool
hash_of(const uint8_t * p, size_t n, unsigned length, uint8_t hash[64])
{
	for (size_t at = 0; at + length <= n;) {
		size_t bytes = 0;
		const uint8_t * nal;
		uint8_t raw[512];
		unsigned size = 0, zeroes = 0, i = 0;

		for (unsigned k = 0; k < length; k++) {
			bytes = bytes << 8 | p[at++];
		}
		nal = p + at;
		at += bytes;
		if (at > n || bytes < 4 || nal[0] >> 1 != 40 || nal[1] != 1) {
			continue;
		}
		for (size_t k = 2; k < bytes && size < sizeof(raw); k++) {
			if (zeroes >= 2 && nal[k] == 3) {
				zeroes = 0;
				continue;
			}
			zeroes = nal[k] ? 0 : zeroes + 1;
			raw[size++] = nal[k];
		}
		while (i + 2 < size) {
			if (raw[i] == 132 && i + 2 + raw[i + 1] <= size && raw[i + 1] <= 64) {
				memcpy(hash, raw + i + 2, raw[i + 1]);
				return true;
			}
			i += 2 + raw[i + 1];
		}
	}
	return false;
}

struct sum { int64_t pts; uint32_t sum; };

static struct sum *
reference(const char * film, unsigned from, unsigned * count)
{
	AVFormatContext * f = NULL;
	AVPacket * p = av_packet_alloc();
	AVFrame * picture = av_frame_alloc();
	AVCodecContext * c = avcodec_alloc_context3(avcodec_find_decoder(AV_CODEC_ID_HEVC));
	struct sum * s = NULL;
	unsigned n = 0;
	bool begun = from == 0, more = true;

	if (avformat_open_input(&f, film, NULL, NULL) < 0 || avformat_find_stream_info(f, NULL) < 0) {
		fprintf(stderr, "%s: not a film\n", film);
		exit(2);
	}
	avcodec_parameters_to_context(c, f->streams[0]->codecpar);
	c->apply_cropping = 0;
	c->thread_count = 8;
	c->flags |= AV_CODEC_FLAG_OUTPUT_CORRUPT * 0;
	avcodec_open2(c, NULL, NULL);
	*count = 0;
	while (more) {
		more = av_read_frame(f, p) >= 0;
		if (more && n++ >= from && (p->flags & AV_PKT_FLAG_KEY)) {
			begun = true;
		}
		if (more && !begun) {
			av_packet_unref(p);
			continue;
		}
		p->pts = p->dts = n - 1;        /* (raw streams have no times: packets are known by their number) */
		avcodec_send_packet(c, more ? p : NULL);
		av_packet_unref(p);
		while (avcodec_receive_frame(c, picture) >= 0) {
			s = realloc(s, (*count + 1) * sizeof(*s));
			s[(*count)++] = (struct sum) { picture->pts, sum_of(picture) };
		}
	}
	avcodec_free_context(&c);
	avformat_close_input(&f);
	av_frame_free(&picture);
	av_packet_free(&p);
	return s;
}

/* A raw stream's packet with lengths of 4 bytes instead of start codes */
static uint8_t *
lengths(const uint8_t * p, size_t n, size_t * size)
{
	uint8_t * to = malloc(n * 2 + 8);
	size_t begin = 0, i = 0;
	bool in = false;

	*size = 0;
	for (;;) {
		const bool end = i + 3 > n;

		if (end || (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1)) {
			if (in) {
				size_t bytes = (end ? n : i) - begin;

				while (bytes && p[begin + bytes - 1] == 0) {
					bytes--;
				}
				to[*size] = (uint8_t) (bytes >> 24), to[*size + 1] = (uint8_t) (bytes >> 16);
				to[*size + 2] = (uint8_t) (bytes >> 8), to[*size + 3] = (uint8_t) bytes;
				memcpy(to + *size + 4, p + begin, bytes);
				*size += 4 + bytes;
			}
			if (end) {
				return to;
			}
			in = true;
			begin = i += 3;
		} else {
			i++;
		}
	}
}

static bool
film(const char * name, unsigned from, struct hevc_model * m, uint64_t base)
{
	struct hevc * h = calloc(1, sizeof(*h));
	struct hevc_job job = { 0 };
	struct hevc_layout l = { 0 };
	struct hevc_run r = { 0 };
	AVFormatContext * f = NULL;
	AVPacket * p = av_packet_alloc();
	unsigned expected, right = 0, wrong = 0, silent = 0, early = 0, most = 0, n = 0, hashes = 0, length;
	uint32_t generation = ~0U, stream_room = 0;
	uint64_t next = base, frames[HEVC_FRAMES], motions[HEVC_FRAMES];
	struct sum * s = reference(name, from, &expected);
	const char * why = NULL;
	bool begun = from == 0, raw;

	retries = 0;
	avformat_open_input(&f, name, NULL, NULL);
	avformat_find_stream_info(f, NULL);
	{
		const uint8_t * x = f->streams[0]->codecpar->extradata;
		const int size = f->streams[0]->codecpar->extradata_size;
		int at = 23;

		raw = size < 23 || x[0] != 1;
		length = raw ? 4 : (x[21] & 3) + 1;
		for (unsigned i = 0; !raw && i < x[22]; i++) {
			const unsigned k = x[at + 1] << 8 | x[at + 2];

			at += 3;
			for (unsigned j = 0; j < k; j++) {
				const unsigned bytes = x[at] << 8 | x[at + 1];

				if (hevc_parameters(h, x + at + 2, bytes) != HEVC_OK) {
					printf("%s: %s\n", name, h->why);
				}
				at += 2 + bytes;
			}
		}
	}
	while (why == NULL && av_read_frame(f, p) >= 0) {
		enum hevc_result e;
		struct tvpi_hevc_decode d = { 0 };
		uint32_t where = 0, sum;
		unsigned k = 0;
		uint8_t hash[64];
		bool hashed, as_hashed = true;

		if (n++ >= from && (p->flags & AV_PKT_FLAG_KEY)) {
			begun = true;
		}
		if (raw) {
			size_t size;
			uint8_t * q = lengths(p->data, (size_t) p->size, &size);

			av_packet_unref(p);
			av_new_packet(p, (int) size);
			memcpy(p->data, q, size);
			free(q);
		}
		if (!begun) {
			/* (a container has the parameter sets at its beginning, where a raw stream has them on the way) */
			for (size_t at = 0; at + length < (size_t) p->size;) {
				size_t bytes = 0;

				for (unsigned i = 0; i < length; i++) {
					bytes = bytes << 8 | p->data[at++];
				}
				if (bytes <= (size_t) p->size - at && (p->data[at] >> 1 == 33 || p->data[at] >> 1 == 34)) {
					(void) hevc_parameters(h, p->data + at, bytes);
				}
				at += bytes;
			}
			av_packet_unref(p);
			continue;
		}
		e = hevc_picture(h, p->data, (size_t) p->size, length, &job);
		if (e == HEVC_NOT_DECODABLE || e == HEVC_NO_PICTURE) {
			early++;
			av_packet_unref(p);
			continue;
		}
		if (e == HEVC_UNSUPPORTED) {
			printf("none  %s: %s\n", strrchr(name, '/') ? strrchr(name, '/') + 1 : name, h->why);
			return true;            /* (Apple's software decoder is asked then) */
		}
		if (e != HEVC_OK) {
			why = h->why;
			break;
		}
		if (h->generation != generation || (uint32_t) p->size > stream_room) {
			/* another size: the kernel's memory, all new */
			if (h->generation != generation && !hevc_layout_of(&l, h->active->width, h->active->height, h->active->bits)) {
				why = "a size that is none";
				break;
			}
			if (h->generation != generation) {
				next = base;
				for (unsigned i = 0; i < HEVC_FRAMES && i <= h->active->pictures; i++) {
					frames[i] = take(&next, l.frame);
					motions[i] = take(&next, l.motion);
				}
				r.pu_bytes = hevc_room(l.width * l.height / 4);
				r.coeff_bytes = hevc_room(l.width * l.height);
				r.pu = take(&next, r.pu_bytes);
				r.coeff = take(&next, r.coeff_bytes);
				r.commands = take(&next, HEVC_MOST_COMMANDS * 8);
				generation = h->generation;
			}
			stream_room = (uint32_t) p->size * 2;
			r.stream = take(&next, stream_room + 64);
		}
		d.stream = (uint32_t) p->size, d.commands = job.count, d.config = job.config, d.poc = job.poc;
		memcpy(d.references, job.references, 16);
		d.frame = job.frame, d.collocated = job.collocated, d.motion = job.motion;
		if (job.missing) {
			why = "references are missing";
			break;
		}
		if (!hevc_job_ok(&d, &l, h->active->pictures + 1U, stream_room, HEVC_MOST_COMMANDS)) {
			why = "the kernel refuses the job";
			break;
		}
		memcpy(ram + r.stream, p->data, (size_t) p->size);
		if (!hevc_commands((struct tvpi_hevc_command *) (ram + r.commands), (struct tvpi_hevc_command *) job.commands, job.count, r.stream, d.stream,
		    &where)) {
			printf("%s: command %u is %#x = %#x\n", name, where, job.commands[where].address, job.commands[where].data);
			why = "the kernel refuses the list";
			break;
		}
		most = job.count > most ? job.count : most;
		r.count = job.count, r.config = job.config, r.poc = job.poc, r.layout = &l;
		r.frame = frames[d.frame], r.motion = motions[d.frame];
		r.collocated = d.collocated == HEVC_NONE ? 0 : motions[d.collocated];
		for (unsigned i = 0; i < 16; i++) {
			r.references[i] = frames[d.references[i]];
		}
		for (;;) {
			uint32_t status;

			phase = 0;
			hevc_begin_phase1(&r, reg, m);
			if (phase != HEVC_MODEL_PHASE1) {
				why = "phase 1 did not begin";
				break;
			}
			if (hevc_model_read(m, 0x74) == r.count) {
				break;
			}
			status = hevc_model_read(m, 0x38) & 24;
			if (status == 0) {
				why = "phase 1 stopped";
				break;
			}
			retries++;
			if (status & 8) {
				r.coeff_bytes = hevc_room(r.coeff_bytes + 1);
				r.coeff = take(&next, r.coeff_bytes);
			}
			if (status & 16) {
				r.pu_bytes = hevc_room(r.pu_bytes + 1);
				r.pu = take(&next, r.pu_bytes);
			}
		}
		if (why) {
			break;
		}
		phase = 0;
		hevc_begin_phase2(&r, reg, m);
		if (phase != HEVC_MODEL_PHASE2) {
			why = "phase 2 did not begin";
			break;
		}
		hashed = hash_of(p->data, (size_t) p->size, length, hash);
		sum = sum_of_columns(ram + r.frame, &l, hashed ? hash : NULL, &as_hashed);
		hashes += hashed;
		while (k < expected && s[k].pts != (int64_t) n - 1) {
			k++;
		}
		if (hashed ? as_hashed : k < expected && s[k].sum == sum) {
			right++;
			silent += k == expected;
		} else if (k == expected && !hashed) {
			silent++;               /* (not to be shown: compared through those that refer to it) */
		} else {
			wrong++;
			if (wrong < 4) {
				printf("%s: packet %u (POC %d) is wrong\n", name, n - 1, (int32_t) job.poc);
			}
		}
		if (wordy) {
			printf("  packet %u: POC %d, frame %u, %u commands, %d bytes: %s\n", n - 1, (int32_t) job.poc, job.frame, job.count, p->size,
			    hashed ? as_hashed ? "as its hash" : k < expected && s[k].sum == sum ? "NOT AS ITS HASH, but as ffmpeg's" : "NOT AS ITS HASH" : k == expected ? "not shown" : s[k].sum == sum ? "right" : "WRONG");
		}
		av_packet_unref(p);
	}
	{
		const bool ok = (from && !begun) || why == NULL && wrong == 0 && right >= expected && right > 0 && hevc_model_faults(m) == 0;

		printf("%s  %s%s: %ux%u, %u bits: %u right (%u by their hash; ffmpeg shows %u), %u wrong, %u not shown, %u skipped; at most %u commands", ok ? "ok  " : "FAIL",
		    strrchr(name, '/') ? strrchr(name, '/') + 1 : name, from ? " (after a seek)" : "", l.width, l.height, l.bits, right, hashes, expected, wrong,
		    silent, early, most);
		if (retries) {
			printf("; %u times more memory", retries);
		}
		printf("%s%s\n", why ? ": " : "", why ? why : "");
		avformat_close_input(&f);
		av_packet_free(&p);
		free(job.commands);
		free(h);
		free(s);
		return ok;
	}
}

int
main(int argc, char ** argv)
{
	unsigned from = 0, failed = 0;
	const struct hevc_model_memory memory = { NULL, ram_read, ram_write };
	bool back = false;
	int o;

	while ((o = getopt(argc, argv, "bvs:")) != -1) {
		if (o == 'v') { wordy = true; } else if (o == 'b') { back = true; } else if (o == 's') { from = (unsigned) atoi(optarg); } else { return 2; }
	}
	ram = mmap(NULL, RAM, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
	av_log_set_level(AV_LOG_ERROR);
	for (int i = optind; i < argc; i++) {
		struct hevc_model * m = hevc_model_new(&memory);

		if (back) {
			failed += !film(argv[i], 0, m, BASE);
		}
		failed += !film(argv[i], from, m, back ? RAM / 2 : BASE);
		fflush(stdout);
	}
	return failed != 0;
}
