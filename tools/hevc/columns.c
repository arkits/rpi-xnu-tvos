/* the kernel's BCM2711Columns.h against the same thing said plainly: random columns, all kinds of cuts */
#include "../../src/xnu-on-pi/xnu/iokit/Kernel/BCM2711Columns.h"
#include <stdio.h>
#include <stdlib.h>

int
main(void)
{
	enum { COLUMNS = 6, ROWS = 24 };
	static uint8_t from[COLUMNS * ROWS * 128] __attribute__((aligned(64)));
	static uint8_t to[ROWS * 1600];
	unsigned tried = 0;

	srandom(1);
	for (size_t i = 0; i < sizeof(from); i++) {
		from[i] = (uint8_t) (random() >> 7);
	}
	for (unsigned bits = 8; bits <= 10; bits += 2) {
		const uint32_t across = bits == 8 ? 128 : 96, bytes = bits == 8 ? 1 : 2;

		for (uint32_t left = 0; left < 2 * across; left += 1 + (uint32_t) random() % 9) {
			for (uint32_t width = 1; left + width <= COLUMNS * across; width += 1 + (uint32_t) random() % 13) {
				const uint32_t stride = width * bytes + (uint32_t) random() % 7 * 2;

				memset(to, 0xa5, sizeof(to));
				columns_copy(to, stride, from, ROWS * 128, bits, left, width, ROWS);
				for (uint32_t y = 0; y < ROWS; y++) {
					for (uint32_t x = 0; x < stride; x++) {
						const uint32_t s = left + x / bytes;
						const uint8_t * line = from + s / across * ROWS * 128 + y * 128;
						uint32_t word, is;

						if (x >= width * bytes) {
							is = 0xa5;
						} else if (bits == 8) {
							is = line[s % 128];
						} else {
							memcpy(&word, line + s % 96 / 3 * 4, 4);
							is = (word >> 10 * (s % 96 % 3) & 1023) << 6 >> 8 * (x & 1) & 255;
						}
						if (to[y * stride + x] != is) {
							printf("FAIL columns: %u bits, from %u, %u wide: line %u, byte %u\n", bits, left, width, y, x);
							return 1;
						}
					}
				}
				tried++;
			}
		}
	}
	printf("ok    columns: %u cuts\n", tried);
	return 0;
}
