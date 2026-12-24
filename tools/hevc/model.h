/* A model of the Pi 4's HEVC decoder (model.c), for QEMU's bcm2711-hevc device and for tools/hevc/test.c */
#ifndef HEVC_MODEL_H
#define HEVC_MODEL_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct hevc_model_memory {
	void * opaque;
	bool (*read)(void * opaque, uint64_t address, void * to, size_t n);
	bool (*write)(void * opaque, uint64_t address, const void * from, size_t n);
};

enum { HEVC_MODEL_IDLE = 0, HEVC_MODEL_PHASE1 = 1, HEVC_MODEL_PHASE2 = 2 };     /* what a write has ended */

struct hevc_model;
struct hevc_model * hevc_model_new(const struct hevc_model_memory * memory);
/* A register written: the phase it began is over when this returns (its interrupt is the caller's), or 0 */
int hevc_model_write(struct hevc_model * m, uint32_t address, uint32_t value);
uint32_t hevc_model_read(struct hevc_model * m, uint32_t address);
/* How often something was not as the hardware needs it (each is told on stderr as "hevc: BAD: ...") */
unsigned hevc_model_faults(const struct hevc_model * m);
#endif
