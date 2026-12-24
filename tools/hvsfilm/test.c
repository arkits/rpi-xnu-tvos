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
static uint8_t *ram; static const uint32_t ram_at = 0x10000000; static const size_t ram_size = 64 << 20;
static int address_space_memory;
static int address_space_read(void *as, uint32_t at, int attrs, void *to, size_t n)
{
	(void) as; (void) attrs;
	if (at < ram_at || at - ram_at + n > ram_size) { return 1; }
	memcpy(to, ram + (at - ram_at), n);
	return MEMTX_OK;
}
#include "rpx_hvs_planes.h"

enum { W = 1920, H = 1080 };
static uint32_t memory[4096];
static uint32_t *screen;
static int failures;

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
	const bool half = sw > 1920 || sh > 1088;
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
	uint32_t rows = (f.height + 15) & ~15u;
	f.pitch = f.ten ? rows + rows / 2 : (f.width + 63) & ~63u;
	f.luma = 0xc0000000 | ram_at;
	f.chroma = f.luma + rows * (f.ten ? 128 : f.pitch);
	memset(ram, 0xaa, 8 << 20);
	for (int p = 0; p < 2; p++) {
		for (uint32_t j = 0; j < f.height >> p; j++) {
			const uint16_t *a = p ? chroma : luma;
			const uint8_t *b = p ? chroma8 : luma8;
			uint8_t *row = ram + (size_t) (j + (p ? rows : 0)) * f.pitch;

			if (f.ten) {
				hvs_pack_row(ram, a + (size_t) j * sw, f.width, j + (p ? rows : 0), f.pitch);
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
	uint32_t *top = (uint32_t *) (ram + (32 << 20));
	memset(top, 0, W * H * 4);
	for (int j = 100; j < 200; j++) { for (int i = 100; i < 200; i++) { top[j * W + i] = 0x80800000; } }
	for (int i = 0; i < W; i++) { top[50 * W + i] = 0xffffffff; }

	uint32_t at = 3904, n;
	memset(memory, 0x11, sizeof(memory));
	hvs_film_kernel(memory + 3840);
	n = hvs_film_plane(memory + at, &f, 3840, 0);
	if (ui) { n += hvs_frame_plane(memory + at + n, 0xc0000000 | (ram_at + (32 << 20)), W * 4, W, H); }
	memory[at + n++] = HVS_END;
	bool good = n <= HVS_LIST_WORDS && hvs_film_lines(&f) <= 15360 && hvsm_compose(memory, at, screen, W, H, true);

	double error = 0; int worst = 0; size_t count = 0;
	for (int j = 0; j < H; j += 3) {
		for (int i = 0; i < W; i += 3) {
			const bool in = i >= x && i < x + w && j >= y && j < y + h;
			double rgb[3] = { 0, 0, 0 };

			if (in) {
				double u = (i - x + .5) / w, v = (j - y + .5) / h, l = wave(0, u, v), b = wave(1, u, v) - .5, r = wave(2, u, v) - .5;
				rgb[0] = l + 2 * (1 - kr[matrix]) * r;
				rgb[2] = l + 2 * (1 - kb[matrix]) * b;
				rgb[1] = (l - kr[matrix] * rgb[0] - kb[matrix] * rgb[2]) / (1 - kr[matrix] - kb[matrix]);
			}
			for (int c = 0; c < 3; c++) {
				double want = 255 * fmin(1, fmax(0, rgb[c]));
				if (ui && j == 50) { want = 255; }
				if (ui && i >= 100 && i < 200 && j >= 100 && j < 200) { want = want * 127 / 255 + (c == 0 ? 128 : 0); }
				int d = abs((int) (screen[j * W + i] >> (16 - 8 * c) & 0xff) - (int) lrint(want));
				/* (at the picture's own edge a pixel may be the one beside it) */
				worst = MAX(worst, d); error += d * d; count++;
			}
		}
	}
	double psnr = 10 * log10(255. * 255 / (error / count + 1e-9));
	bool ok = good && psnr > 50 && worst < 6;
	failures += !ok;
	printf("%s %4dx%-4d %2d bits%s to %4d,%-4d %4dx%-4d matrix %d%s: %u words, %.1f dB, worst %d\n", ok ? "ok  " : "FAIL", sw, sh, ten ? 10 : 8,
	    full ? " full" : "", x, y, w, h, matrix, ui ? ", interface" : "", n, psnr, worst);
	free(luma); free(chroma); free(luma8); free(chroma8);
}

int main(void)
{
	ram = malloc(ram_size); screen = malloc(W * H * 4);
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
