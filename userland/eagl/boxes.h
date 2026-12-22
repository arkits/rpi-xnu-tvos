/*
 * What a picture lacks, as a few boxes of whole tiles (eagl.c: damage(), tvpi_gl_copy_surface()). CoreAnimation mostly
 * redraws one rectangle around all that changed, so there is mostly one; boxes far apart are copied each by itself.
 * Every box added is inside the boxes kept. Tested by itself: scripts/test-boxes.sh.
 */
#ifndef BOXES_H
#define BOXES_H

#include <stdbool.h>
#include <string.h>

#define BOXES           4
#define BOXES_TILE      64              /* (the V3D's tile at 32 bits a pixel) */
#define BOXES_JOB       65536L          /* the pixels a copy of its own costs: boxes that waste no more than this are joined */

struct boxes {
	unsigned count;
	int box[BOXES][4];              /* x0, y0, x1, y1 */
};

static inline long
box_pixels(const int b[4])
{
	return (long)(b[2] - b[0]) * (long)(b[3] - b[1]);
}

static inline void
box_join(int to[4], const int b[4])
{
	to[0] = b[0] < to[0] ? b[0] : to[0];
	to[1] = b[1] < to[1] ? b[1] : to[1];
	to[2] = b[2] > to[2] ? b[2] : to[2];
	to[3] = b[3] > to[3] ? b[3] : to[3];
}

/* The pixels more that are copied if two boxes are made one (less than none if they overlap much). */
static inline long
box_waste(const int a[4], const int b[4])
{
	int both[4] = { a[0], a[1], a[2], a[3] };

	box_join(both, b);
	return box_pixels(both) - box_pixels(a) - box_pixels(b);
}

/* One box more: x0, y0, x1, y1, not empty. */
static inline void
boxes_add(struct boxes *all, int x0, int y0, int x1, int y1)
{
	int b[4] = { x0 < 0 ? 0 : x0 & ~(BOXES_TILE - 1), y0 < 0 ? 0 : y0 & ~(BOXES_TILE - 1),
		(x1 + BOXES_TILE - 1) & ~(BOXES_TILE - 1), (y1 + BOXES_TILE - 1) & ~(BOXES_TILE - 1) };

	if (x1 <= 0 || y1 <= 0) {
		return;
	}
	for (;;) {
		unsigned best = 0;
		long waste = 0;

		for (unsigned i = 0; i < all->count; i++) {
			long w = box_waste(all->box[i], b);

			if (i == 0 || w < waste) {
				best = i, waste = w;
			}
		}
		if (all->count == 0 || (waste > BOXES_JOB && all->count < BOXES)) {
			memcpy(all->box[all->count++], b, sizeof(b));
			return;
		}
		/* made one with the box it fits best; that one may now fit another */
		box_join(b, all->box[best]);
		all->count--;
		memmove(all->box[best], all->box[all->count], sizeof(b));
	}
}
#endif
