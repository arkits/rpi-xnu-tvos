/*
 * HEVC on the Pi 4's own decoder: from a film's packets to what the hardware is told.
 *
 * The hardware decodes slices (their arithmetic code, their blocks, the filters); everything before them is software's:
 * parameter sets, slice headers, which pictures are references and in which order. This is that part, plain C without
 * anything of tvOS in it, so that it is tested on the Mac (tools/hevc). decoder.c is the plug-in around it.
 */
#ifndef TVPI_HEVC_H
#define TVPI_HEVC_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
	HEVC_FRAMES     = 17,           /* 16 references and the picture being decoded */
	HEVC_REFERENCES = 16,           /* the hardware's slots for them */
	HEVC_WIDEST     = 4096,
	HEVC_NO_FRAME   = 0xff,
};

/* One word for one register: phase 1 takes a list of these */
struct hevc_command { uint32_t address, data; };

/* A sequence's frames are numbered from 0 to its SPS's pictures: those it holds, one of them the current, and one more */

/* What the hardware needs for one picture. Frames are numbers under HEVC_FRAMES: each a picture's and its motion's memory. */
struct hevc_job {
	struct hevc_command * commands;
	uint32_t count, room;
	uint32_t config, size, poc;     /* phase 2's registers */
	uint32_t rows;                  /* of coding tree blocks */
	uint8_t frame;
	uint8_t references[HEVC_REFERENCES];    /* the hardware's slots; the picture itself where there is none */
	uint8_t collocated;             /* the frame whose motion is read, or HEVC_NO_FRAME */
	bool motion;                    /* its own is written */
	uint32_t missing;               /* references that never came */
	bool first;                     /* no picture before this one is needed for it or after it */
};

struct hevc_scaling { uint8_t small[6][16], list[3][6][64], dc[2][6]; };       /* 4x4; 8x8, 16x16 and 32x32; by rows */

struct hevc_set {                       /* a short-term reference picture set */
	uint8_t before, after;          /* how many: pictures earlier, then pictures later */
	int32_t delta[16];
	bool used[16];
};

struct hevc_sps {
	bool valid;
	uint32_t width, height;         /* decoded */
	uint32_t left, right, top, bottom;      /* cut off it, in pixels */
	uint8_t profile, bits, layers, log2_poc, pictures;
	uint8_t log2_block, log2_ctb, log2_transform, log2_transform_most, depth_inter, depth_intra;
	bool chroma;                    /* 4:2:0 with as many bits as luma; nothing after it is known otherwise */
	bool scaling, amp, sao, pcm, pcm_unfiltered, long_term, temporal_motion, strong_intra;
	uint8_t pcm_bits, pcm_bits_chroma, log2_pcm, log2_pcm_most;
	uint8_t sets, long_terms;
	struct hevc_set set[65];
	uint32_t long_term_poc[33];
	bool long_term_used[33];
	struct hevc_scaling lists;
	uint32_t across, down;          /* coding tree blocks */
};

struct hevc_pps {
	bool valid;
	uint8_t sps, extra_bits, active[2], qp_depth, tiles_across, tiles_down, log2_merge;
	int8_t qp, cb, cr, beta, tc;
	bool dependent, output_flag, sign_hiding, cabac_init, constrained_intra, transform_skip, qp_delta, slice_chroma_qp;
	bool weighted, weighted_both, transquant_bypass, tiles, wavefront, across_tiles, across_slices;
	bool deblocking_override, deblocking_off, scaling, list_modification, header_extension, uniform;
	uint16_t wide[20], high[22];    /* tiles' sizes where they are not uniform */
	struct hevc_scaling lists;
};

struct hevc {
	struct hevc_sps sps[16];
	struct hevc_pps pps[64];
	struct { bool held, long_term, motion; int32_t poc; } frame[HEVC_FRAMES];
	const struct hevc_sps * active;         /* the sequence being decoded */
	uint32_t generation;                    /* another one each time that is a new one: other sizes, no frame held */
	struct hevc_sps current;
	int32_t poc_before;                     /* the last picture's of the lowest layer */
	bool begun, skip_leading;
	char why[120];                          /* what was wrong, in words */
};

enum hevc_result {
	HEVC_OK, HEVC_BAD, HEVC_UNSUPPORTED,
	HEVC_NOT_DECODABLE,             /* it needs what came before the point where the film begins, or a seek went to */
	HEVC_NO_PICTURE,                /* only messages, or a sequence's end */
};

/* A VPS, SPS or PPS (N bytes with their header, as in the stream) */
enum hevc_result hevc_parameters(struct hevc * h, const uint8_t * nal, size_t n);
/* Whether the hardware decodes what this sequence says (the reason in h->why) */
bool hevc_supported(struct hevc * h, const struct hevc_sps * sps);
/*
 * One picture: N bytes, each NAL after its length of LENGTH bytes. JOB->commands has the caller's memory (or NULL: grown
 * here with realloc()); addresses in it count from DATA's beginning, which the hardware must see from a 64-byte boundary.
 */
enum hevc_result hevc_picture(struct hevc * h, const uint8_t * data, size_t n, unsigned length, struct hevc_job * job);
/* A seek: what comes next has no references here */
void hevc_forget(struct hevc * h);
#endif
