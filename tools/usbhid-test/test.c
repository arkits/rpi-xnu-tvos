/*
 * Host test for bsd/dev/arm/bcm_usb_hid.h: the report-descriptor parser and report decoder the Pi's
 * USB keyboard driver uses. Checks a real air-mouse remote (Nordic 1915:1025) against reports captured
 * from it on a Mac (airmouse-reports.txt, by hidcap.c), QEMU's usb-kbd, and random/truncated descriptors.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#include "../../src/xnu-on-pi/xnu/bsd/dev/arm/bcm_usb_hid.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static const uint8_t airmouse[] = {   /* ioreg ReportDescriptor of 1915:1025 */
#include "airmouse-rd.inc"
};
static const uint8_t qemu_kbd[] = {
	0x05, 0x01, 0x09, 0x06, 0xa1, 0x01, 0x75, 0x01, 0x95, 0x08, 0x05, 0x07, 0x19, 0xe0, 0x29, 0xe7,
	0x15, 0x00, 0x25, 0x01, 0x81, 0x02, 0x95, 0x01, 0x75, 0x08, 0x81, 0x01, 0x95, 0x05, 0x75, 0x01,
	0x05, 0x08, 0x19, 0x01, 0x29, 0x05, 0x91, 0x02, 0x95, 0x01, 0x75, 0x03, 0x91, 0x01, 0x95, 0x06,
	0x75, 0x08, 0x15, 0x00, 0x25, 0xff, 0x05, 0x07, 0x19, 0x00, 0x29, 0xff, 0x81, 0x00, 0xc0,
};

/* The first key in a boot report, or 0. */
static unsigned
first_key(const uint8_t *r, unsigned len, const struct uh_layout *l, struct uh_state *s, bool *used)
{
	uint8_t boot[8];
	*used = uh_report(l, s, r, len, boot);
	return *used ? boot[2] : 0;
}

int
main(void)
{
	struct uh_layout l;
	CHECK(uh_parse(airmouse, sizeof(airmouse), &l));
	CHECK(l.ids);
	CHECK(l.keys.present && l.keys.id == 2 && l.keys.off == 16 && l.keys.count == 6 && l.keys.bits == 8);
	CHECK(l.mods.present && l.mods.id == 2 && l.mods.off == 0 && l.mods.count == 8);
	CHECK(l.cons.present && l.cons.id == 1 && l.cons.off == 0 && l.cons.bits == 16 && l.cons.count == 1);

	/* Replay the capture: every key-down must come out as the expected tvOS key. */
	FILE *f = fopen("airmouse-reports.txt", "r");
	CHECK(f != NULL);
	struct uh_state s = {0};
	char line[256];
	unsigned downs[64], ndown = 0, prev = 0;
	while (f && fgets(line, sizeof(line), f)) {
		unsigned len;
		uint8_t r[64];
		char *p = strstr(line, "len ");
		if (!p || sscanf(p, "len %u:", &len) != 1 || len > sizeof(r)) {
			continue;
		}
		p = strchr(p, ':') + 1;
		for (unsigned i = 0; i < len; i++) {
			r[i] = (uint8_t)strtoul(p, &p, 16);
		}
		bool used;
		unsigned k = first_key(r, len, &l, &s, &used);
		if (used && k && k != prev && ndown < 64) {
			downs[ndown++] = k;
		}
		if (used) {
			prev = k;
		}
	}
	if (f) {
		fclose(f);
	}
	/* Pressed: Up Down Left Left Right OK Back Back Home Menu Play Vol+ Vol- x4 Next Prev Home Home */
	const unsigned want[] = { 0x52, 0x51, 0x50, 0x50, 0x4f, 0x28, 0x29, 0x29, 0x4a, 0x65, 0x2c };
	CHECK(ndown >= sizeof(want) / sizeof(want[0]));
	for (unsigned i = 0; i < sizeof(want) / sizeof(want[0]) && i < ndown; i++) {
		if (downs[i] != want[i]) {
			printf("FAIL key %u: got %02x want %02x\n", i, downs[i], want[i]);
			fails++;
		}
	}
	CHECK(ndown == 13 && downs[11] == 0x4a && downs[12] == 0x4a);   /* volume/track keys: nothing */

	/* A mouse report (ID 3) and a system report (ID 4) change nothing. */
	bool used;
	uint8_t mouse[6] = {3, 1, 5, 0xfb, 0, 0}, sys[2] = {4, 1};
	first_key(mouse, sizeof(mouse), &l, &s, &used);
	CHECK(!used);
	first_key(sys, sizeof(sys), &l, &s, &used);
	CHECK(!used);
	/* Shift+a; a consumer key held while a keyboard key goes down keeps both. */
	uint8_t shift_a[9] = {2, 0x02, 0, 0x04}, home[4] = {1, 0x23, 0x02, 0}, boot[8];
	CHECK(uh_report(&l, &s, shift_a, 9, boot) && boot[0] == 2 && boot[2] == 4);
	CHECK(uh_report(&l, &s, home, 4, boot) && boot[2] == 4 && boot[3] == 0x4a);
	/* the same as keys going down and up: Left Shift, a and the real consumer usage */
	uint32_t down[18];
	CHECK(uh_down(&s, down) == 3 && down[0] == 0x700e1 && down[1] == 0x70004 && down[2] == 0xc0223);
	uint8_t volume[4] = {1, 0xe9, 0, 0};    /* not a key of the serial console's, but it has a usage */
	CHECK(uh_report(&l, &s, volume, 4, boot) && boot[3] == 0 && uh_down(&s, down) == 3 && down[2] == 0xc00e9);
	uint8_t rollover[9] = {2, 0, 0, 1, 1, 1, 1, 1, 1};
	CHECK(!uh_report(&l, &s, rollover, 9, boot));

	/* QEMU's usb-kbd: the boot layout without report IDs. */
	struct uh_layout q, b;
	CHECK(uh_parse(qemu_kbd, sizeof(qemu_kbd), &q));
	uh_boot_layout(&b);
	CHECK(!q.ids && q.mods.present && q.mods.off == 0 && q.keys.off == 16 && q.keys.count == 6 && !q.cons.present);
	CHECK(q.mods.off == b.mods.off && q.keys.off == b.keys.off && q.keys.count == b.keys.count);
	uint8_t right[8] = {0, 0, 0x4f};
	struct uh_state qs = {0};
	CHECK(uh_report(&q, &qs, right, 8, boot) && boot[2] == 0x4f);

	/* Garbage and every truncation must not crash (run under ASan). */
	for (unsigned n = 0; n <= sizeof(airmouse); n++) {
		(void)uh_parse(airmouse, n, &l);
	}
	srand(1);
	for (int t = 0; t < 200000; t++) {
		uint8_t rd[96], rep[16];
		unsigned n = (unsigned)rand() % sizeof(rd);
		for (unsigned i = 0; i < n; i++) {
			rd[i] = (uint8_t)rand();
		}
		for (unsigned i = 0; i < sizeof(rep); i++) {
			rep[i] = (uint8_t)rand();
		}
		if (uh_parse(rd, n, &l)) {
			struct uh_state z = {0};
			(void)uh_report(&l, &z, rep, (unsigned)rand() % sizeof(rep), boot);
		}
	}
	printf(fails ? "FAIL (%d)\n" : "PASS\n", fails);
	return fails != 0;
}
