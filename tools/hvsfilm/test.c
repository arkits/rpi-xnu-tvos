/*
 * Films on the Pi 4's display controller, checked on the Mac: the kernel's display lists and pixel layouts
 * (src/xnu-on-pi/xnu/iokit/Kernel/BCM2711Film.h) given to QEMU's model of the hardware (rpx_hvs_planes.h, which knows only the
 * list's words), and the picture that comes out compared with the film's own, converted and scaled here in floating point.
 * usage: run.sh (some seconds)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <math.h>
#include <time.h>
#include "BCM2711Film.h"
#include "BCM2711Screen.h"

/* the little of QEMU the model uses */
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define g_malloc malloc
#define g_free free
#define g_new(t, n) ((t *) malloc(sizeof(t) * (n)))
static void autofree(void *p) { free(*(void **) p); }
#define g_autofree __attribute__((cleanup(autofree)))
typedef uint64_t hwaddr;
#define MEMTX_OK 0
#define MEMTXATTRS_UNSPECIFIED 0
static uint32_t ldl_le_p(const void *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint8_t *ram; static const uint32_t ram_at = 0x10000000; static const size_t ram_size = 96 << 20;
static int address_space_memory;
static int address_space_read(void *as, uint32_t at, int attrs, void *to, size_t n)
{
	(void) as; (void) attrs;
	if (at < ram_at || at - ram_at + n > ram_size) { return 1; }
	memcpy(to, ram + (at - ram_at), n);
	return MEMTX_OK;
}
#include "rpx_hvs_planes.h"

enum { W = 1920, H = 1080 };                    /* what the window server draws */
static int SW, SH;                              /* what goes to the TV */
static struct hvs_place place;                  /* where on it that is */
static uint32_t memory[4096];
static uint32_t *screen;
static int failures;
static bool as_decoded;                         /* the film's picture as the Pi 4's decoder leaves it: in columns, 8 bits too */

/* the film: smooth waves, so that a pixel's neighbours are like it, and each channel its own */
static double wave(int ch, double x, double y)
{
	return ch == 0 ? 0.5 + 0.3 * sin(x * 9) * cos(y * 7) + 0.1 * x : ch == 1 ? 0.5 + 0.25 * sin(x * 5 + y * 3) : 0.5 + 0.25 * cos(x * 4 - y * 6);
}

static void one(int sw, int sh, int x, int y, int w, int h, bool ten, bool full, int matrix, bool ui)
{
	static const double kr[] = { 0.299, 0.2126, 0.2627 }, kb[] = { 0.114, 0.0722, 0.0593 };
	struct hvs_film f = { .ten = ten, .x = x, .y = y, .w = w, .h = h, .matrix = matrix, .full = full };
	const int cw = sw / 2, chh = sh / 2;
	const bool half = !as_decoded && SW == W && (sw > 1920 || sh > 1088);
	uint16_t *luma = malloc((size_t) sw * sh * 2), *chroma = malloc((size_t) sw * chh * 2);
	uint8_t *luma8 = malloc((size_t) sw * sh), *chroma8 = malloc((size_t) sw * chh);

	for (int j = 0; j < sh; j++) {
		for (int i = 0; i < sw; i++) {
			double v = wave(0, (i + .5) / sw, (j + .5) / sh);
			luma[j * sw + i] = (uint16_t) lrint(full ? v * 1023 : 64 + v * 876) << 6;
			luma8[j * sw + i] = (uint8_t) lrint(full ? v * 255 : 16 + v * 219);
		}
	}
	for (int j = 0; j < chh; j++) {
		for (int i = 0; i < cw; i++) {
			for (int c = 0; c < 2; c++) {
				double v = wave(1 + c, (i + .25) / cw, (j + .5) / chh) - 0.5;    /* (on the left one of its two pixels) */
				chroma[j * sw + 2 * i + c] = (uint16_t) lrint(512 + v * (full ? 1023 : 896)) << 6;
				chroma8[j * sw + 2 * i + c] = (uint8_t) lrint(128 + v * (full ? 255 : 224));
			}
		}
	}
	/* as the kernel's filmCopy() lays it out */
	f.width = half ? sw / 2 & ~1 : sw;
	f.height = half ? sh / 2 & ~1 : sh;
	f.ten = ten && !half;
	f.columns = as_decoded;
	uint32_t rows = (f.height + 15) & ~15u;
	f.pitch = f.ten || f.columns ? rows + rows / 2 : (f.width + 63) & ~63u;
	f.luma = 0xc0000000 | ram_at;
	f.chroma = f.luma + rows * (f.ten || f.columns ? 128 : f.pitch);
	memset(ram, 0xaa, 48 << 20);
	for (int p = 0; p < 2; p++) {
		for (uint32_t j = 0; j < f.height >> p; j++) {
			const uint16_t *a = p ? chroma : luma;
			const uint8_t *b = p ? chroma8 : luma8;
			uint8_t *row = ram + (size_t) (j + (p ? rows : 0)) * f.pitch;

			if (f.ten) {
				hvs_pack_row(ram, a + (size_t) j * sw, f.width, j + (p ? rows : 0), f.pitch);
			} else if (f.columns) {
				for (uint32_t i = 0; i < f.width; i++) {
					ram[(size_t) (i / 128) * f.pitch * 128 + (j + (p ? rows : 0)) * 128 + i % 128] = b[(size_t) j * sw + i];
				}
			} else if (!half) {
				hvs_copy_row(row, b + (size_t) j * sw, f.width);
			} else if (ten) {
				hvs_halve_row_ten(row, a + (size_t) 2 * j * sw, a + (size_t) (2 * j + 1) * sw, f.width, p);
			} else {
				hvs_halve_row(row, b + (size_t) 2 * j * sw, b + (size_t) (2 * j + 1) * sw, f.width, p);
			}
		}
	}
	/* the interface: clear, but for a half red, half see-through square, and an opaque white line */
	uint32_t *top = (uint32_t *) (ram + (48 << 20));
	memset(top, 0, W * H * 4);
	for (int j = 100; j < 200; j++) { for (int i = 100; i < 200; i++) { top[j * W + i] = 0x80800000; } }
	for (int i = 0; i < W; i++) { top[50 * W + i] = 0xffffffff; }

	uint32_t at = 3904, n;
	memset(memory, 0x11, sizeof(memory));
	hvs_film_kernel(memory + 3840);
	hvs_film_place(&f, W, H, &place);
	n = hvs_film_plane(memory + at, &f, 3840, 0);
	if (ui) { n += hvs_frame_plane(memory + at + n, 0xc0000000 | (ram_at + (48 << 20)), W * 4, W, H, &place, 3840, hvs_film_lines(&f)); }
	memory[at + n++] = HVS_END;
	bool good = n <= HVS_LIST_WORDS && hvs_film_lines(&f) + hvs_lines_of(W) <= HVS_LINE_WORDS && hvsm_compose(memory, at, screen, SW, SH, true);

	double error = 0; int worst = 0; size_t count = 0;
	for (int j = 0; j < SH; j += 3) {
		for (int i = 0; i < SW; i += 3) {
			const bool in = i >= (int) f.x && i < (int) (f.x + f.w) && j >= (int) f.y && j < (int) (f.y + f.h);
			/* the interface's pixel here; those beside the edges of what is drawn in it are a bit of both: not looked at */
			const double px = (i + .5 - place.x) * W / place.w, py = (j + .5 - place.y) * H / place.h;
			const bool line = ui && py >= 50 && py < 51, box = ui && px >= 100 && px < 200 && py >= 100 && py < 200;
			double rgb[3] = { 0, 0, 0 };

			if (SW != W && ui && ((py > 49 && py < 52) || ((fabs(px - 100) < 1 || fabs(px - 200) < 1) && py > 99 && py < 201) ||
			    ((fabs(py - 100) < 1 || fabs(py - 200) < 1) && px > 99 && px < 201))) { continue; }
			if (in) {
				double u = (i - (int) f.x + .5) / f.w, v = (j - (int) f.y + .5) / f.h;
				double l = wave(0, u, v), b = wave(1, u, v) - .5, r = wave(2, u, v) - .5;
				rgb[0] = l + 2 * (1 - kr[matrix]) * r;
				rgb[2] = l + 2 * (1 - kb[matrix]) * b;
				rgb[1] = (l - kr[matrix] * rgb[0] - kb[matrix] * rgb[2]) / (1 - kr[matrix] - kb[matrix]);
			}
			for (int c = 0; c < 3; c++) {
				double want = 255 * fmin(1, fmax(0, rgb[c]));
				if (line) { want = 255; }
				if (box) { want = want * 127 / 255 + (c == 0 ? 128 : 0); }
				int d = abs((int) (screen[j * SW + i] >> (16 - 8 * c) & 0xff) - (int) lrint(want));
				/* (at the picture's own edge a pixel may be the one beside it) */
				worst = MAX(worst, d); error += d * d; count++;
			}
		}
	}
	double psnr = 10 * log10(255. * 255 / (error / count + 1e-9));
	bool ok = good && psnr > 50 && worst < 6;
	failures += !ok;
	printf("%s %4dx%-4d %2d bits%s to %4d,%-4d %4dx%-4d matrix %d%s: %u words, %.1f dB, worst %d\n", ok ? "ok  " : "FAIL", sw, sh, ten ? 10 : 8,
	    as_decoded ? " columns" : full ? " full" : "", x, y, w, h, matrix, ui ? ", interface" : "", n, psnr, worst);
	free(luma); free(chroma); free(luma8); free(chroma8);
}

static void screen_is(int w, int h, int x, int y, int pw, int ph)
{
	SW = w; SH = h;
	place = (struct hvs_place) { x, y, pw, ph };
	printf("a screen of %dx%d, the interface at %d,%d %dx%d\n", w, h, x, y, pw, ph);
}

/* What a TV says of itself, made up here byte by byte: one of 4K at 60 Hz, one of 4K at 30, one of 1080p, one damaged */
static void whole(uint8_t *b)
{
	uint8_t sum = 0;
	for (int i = 0; i < 127; i++) { sum += b[i]; }
	b[127] = -sum;
}

static void edid(const char *what, bool big, int mhz, const uint8_t *blocks, unsigned n, uint32_t uhd, bool sixty)
{
	uint8_t a[128] = { 0, 255, 255, 255, 255, 255, 255, 0 }, b[128] = { 2, 3 };
	/* 3840x2160 at 60 Hz: 594 MHz, 560 and 90 between pictures; 1920x1080: 148.5 MHz, 280 and 45 */
	static const uint8_t uhd60[] = { 0x08, 0xe8, 0x00, 0x30, 0xf2, 0x70, 0x5a, 0x80 }, hd60[] = { 0x02, 0x3a, 0x80, 0x18, 0x71, 0x38, 0x2d, 0x40 };
	static const uint8_t name[] = { 0, 0, 0, 0xfc, 0, 'T', 'V', ' ', 'O', 'N', 'E', '\n', ' ' };
	struct screen_about s;

	memcpy(a + 54, big ? uhd60 : hd60, 8);
	memcpy(a + 72, name, sizeof(name));
	a[126] = 1;
	whole(a);
	memcpy(b + 4, blocks, n);
	const uint8_t hdmi[] = { 0x67, 0x03, 0x0c, 0x00, 0x10, 0x00, 0xb8, 60 }, two[] = { 0x67, 0xd8, 0x5d, 0xc4, 0x01, mhz / 5, 0x80, 0x00 };
	memcpy(b + 4 + n, hdmi, 8);
	memcpy(b + 12 + n, two, mhz > 300 ? 8 : 0);
	b[2] = 12 + n + (mhz > 300 ? 8 : 0);
	whole(b);
	int more = screen_first(&s, a);
	if (more == 1) { screen_more(&s, b); }
	bool ok = more == 1 && s.uhd == uhd && screen_takes_4k60(&s) == sixty && !strcmp(s.name, "TV ONE") && s.width == (big ? 3840 : 1920) &&
	    s.height == (big ? 2160 : 1080) && s.hz == 60 && s.mhz == (uint32_t) mhz;
	a[60]++;
	ok = ok && screen_first(&s, a) < 0;
	/* (a length that runs past the block's end is not followed) */
	b[4] = 0x5f; b[2] = 6; whole(b); memset(&s, 0, sizeof(s)); screen_more(&s, b); ok = ok && s.uhd == 0;
	failures += !ok;
	printf("%s a TV: %s\n", ok ? "ok  " : "FAIL", what);
}

int main(void)
{
	static const uint8_t all[] = { 0x45, 16, 31, 95, 97, 96, 0xe2, 6, 5 }, slow[] = { 0x43, 16, 95, 93 }, none[] = { 0x42, 16, 31 };

	ram = malloc(ram_size); screen = malloc(4096 * 2160 * 4);
	edid("4K at 60 Hz", true, 600, all, sizeof(all), 60, true);
	edid("4K at 60 Hz, but HDMI 1.4's signals", false, 300, all, sizeof(all), 60, false);
	edid("4K at 30 Hz", false, 300, slow, sizeof(slow), 30, false);
	edid("1080p", false, 300, none, sizeof(none), 0, false);
	screen_is(3840, 2160, 0, 0, 3840, 2160);
	for (int ten = 0; ten < 2; ten++) {
		one(3840, 2160, 0, 0, 1920, 1080, ten, false, 2, true);         /* pixel for pixel */
		one(3840, 1608, 0, 138, 1920, 804, ten, false, 1, true);
		one(1920, 1080, 0, 0, 1920, 1080, ten, false, 1, true);
		one(1280, 720, 0, 0, 1920, 1080, ten, false, 1, false);
		one(720, 480, 240, 0, 1440, 1080, ten, false, 0, true);
		one(3840, 2160, 600, 301, 1301, 731, ten, false, 1, true);      /* in a window */
		one(4096, 2160, 0, 34, 1920, 1012, ten, false, 1, true);
	}
	as_decoded = true;
	for (int ten = 0; ten < 2; ten++) {
		one(3840, 2160, 0, 0, 1920, 1080, ten, false, 1, true);
		one(1920, 1080, 0, 0, 1920, 1080, ten, false, 1, true);
		one(1918, 1078, 0, 0, 1920, 1080, ten, false, 1, false);
	}
	screen_is(W, H, 0, 0, W, H);
	for (int ten = 0; ten < 2; ten++) {
		one(3840, 2160, 0, 0, 1920, 1080, ten, false, 1, true);
		one(4096, 1716, 0, 138, 1920, 804, ten, false, 1, true);
		one(1920, 1080, 0, 0, 1920, 1080, ten, false, 1, true);
		one(1920, 1080, 700, 300, 401, 225, ten, false, 1, true);
	}
	as_decoded = false;
	screen_is(4096, 2160, 128, 0, 3840, 2160);
	one(3840, 2160, 0, 0, 1920, 1080, true, false, 1, true);
	screen_is(2560, 1440, 0, 0, 2560, 1440);
	one(1920, 1080, 0, 0, 1920, 1080, true, false, 1, true);
	screen_is(W, H, 0, 0, W, H);
	for (int ten = 0; ten < 2; ten++) {
		one(1920, 1080, 0, 0, 1920, 1080, ten, false, 1, true);
		one(1920, 1080, 0, 0, 1920, 1080, ten, true, 0, false);
		one(1920, 804, 0, 138, 1920, 804, ten, false, 1, true);         /* a film's own shape */
		one(1280, 720, 0, 0, 1920, 1080, ten, false, 1, true);
		one(720, 576, 240, 0, 1440, 1080, ten, false, 0, true);
		one(720, 480, 0, 0, 1920, 1080, ten, false, 0, true);
		one(640, 360, 0, 0, 1920, 1080, ten, true, 2, true);
		one(3840, 2160, 0, 0, 1920, 1080, ten, false, 2, true);
		one(3840, 1608, 0, 138, 1920, 804, ten, false, 1, true);
		one(1920, 1080, 700, 300, 960, 540, ten, false, 1, true);       /* in a window: averaged */
		one(1920, 1080, 600, 301, 1301, 731, ten, false, 1, true);
		one(1920, 1080, 700, 300, 401, 225, ten, false, 1, true);
		one(426, 240, 3, 7, 1901, 1069, ten, false, 0, true);
	}
	/* how long a frame's copy takes on this machine (a Pi's A72 is some 5 times slower) */
	uint8_t *from = calloc(1, 1920 * 1088 * 4), *to = malloc(1920 * 1088 * 4);
	for (int ten = 0; ten < 2; ten++) {
		clock_t began = clock();
		for (int k = 0; k < 100; k++) {
			for (int j = 0; j < 1620; j++) {
				if (ten) { hvs_pack_row(to, (uint16_t *) from + j * 1920, 1920, j, 1632); } else { hvs_copy_row(to + j * 1920, from + j * 1920, 1920); }
			}
		}
		printf("a 1080p frame of %d bits: %.2f ms\n", ten ? 10 : 8, (double) (clock() - began) / CLOCKS_PER_SEC * 10);
	}
	printf(failures ? "FAIL: %d\n" : "PASS\n", failures);
	return failures != 0;
}
