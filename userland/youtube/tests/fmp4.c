/* fmp4.h against ffprobe: writes each sample of FILE as "pts dts size sync crc", FILE given in pieces of N bytes (0: random).
 * usage: fmp4 FILE N */
#include <stdio.h>
#include "../fmp4.h"
static unsigned total;
static void track(void *c, const struct fmp4_track *t) { (void)c; fprintf(stderr, "%s %ux%u %u ch %u Hz, %.2f s\n", t->video ? "video" : "audio", t->width, t->height, t->channels, t->rate, t->duration); }
static void samples(void *c, const struct fmp4_sample *s, unsigned n, const uint8_t *b)
{
	(void)c;
	for (unsigned i = 0; i < n; i++) {
		uint32_t h = 1, g = 0;          /* adler32, as ffprobe's data_hash */
		for (uint32_t k = 0; k < s[i].size; k++) { h = (h + b[k]) % 65521; g = (g + h) % 65521; }
		b += s[i].size;
		printf("%.4f %.4f %u %d %08x\n", s[i].pts, s[i].dts, s[i].size, s[i].sync, g << 16 | h);
		total++;
	}
}
int
main(int argc, char **argv)
{
	FILE *in = argc == 3 ? fopen(argv[1], "rb") : NULL;
	struct fmp4 f = { .track = track, .samples = samples };
	static uint8_t buf[1 << 20];
	size_t n, step = in ? (size_t)atoi(argv[2]) : 0;
	if (!in) { return 2; }
	srand(7);
	while ((n = fread(buf, 1, step ? step : (size_t)(rand() % 20000 + 1), in)) != 0) {
		if (!fmp4_append(&f, buf, n)) { fprintf(stderr, "error: %s\n", f.error); return 1; }
	}
	fprintf(stderr, "%u samples, %zu bytes left\n", total, f.len);
	fmp4_free(&f);
	return 0;
}
