/*
 * The registers of the Pi 4's HEVC decoder, by what they do (offsets from 0xfeb00000; learnt from Linux's driver for it).
 * Phase 1 takes the arithmetic code apart: a list of register writes, fetched and done by the hardware itself, which waits
 * where STATUS is written until the decoder is at that block. Phase 2 makes the picture of what phase 1 left in memory.
 */
#ifndef TVPI_HEVC_REGISTERS_H
#define TVPI_HEVC_REGISTERS_H
enum {
	H_SPS0          = 0x00,
	H_SPS1          = 0x04,
	H_PPS           = 0x08,
	H_SLICE         = 0x0c,
	H_TILESTART     = 0x10,
	H_TILEEND       = 0x14,
	H_SLICESTART    = 0x18,
	H_MODE          = 0x1c,
	H_QP            = 0x30,
	H_CONTROL       = 0x34,         /* go on from this block */
	H_STATUS        = 0x38,         /* in the list: wait for the end at a block; read: errors */
	H_VERSION       = 0x3c,
	H_BFBASE        = 0x40,         /* the slice's bytes: address / 64 */
	H_BFNUM         = 0x44,
	H_BFCONTROL     = 0x48,         /* the address's lower bits; 64: with emulation prevention bytes; 128: stop */
	H_PUWBASE       = 0x50,
	H_PUWSTRIDE     = 0x54,
	H_COEFFWBASE    = 0x58,
	H_COEFFWSTRIDE  = 0x5c,
	H_SLICECMDS     = 0x60,
	H_BEGINTILEEND  = 0x64,
	H_TRANSFER      = 0x68,         /* the arithmetic decoder's state: kept or taken back */
	H_CFBASE        = 0x6c,         /* the list; this one starts phase 1 */
	H_CFNUM         = 0x70,
	H_CFSTATUS      = 0x74,         /* how many of the list are done */
	H_CONTEXTS      = 0x1000,       /* the arithmetic decoder's 154 states */
	H_FACTORS       = 0x2000,       /* scaling factors, 4064 bytes */
	H_MESSAGES      = 0x4000,       /* the slice for phase 2, 16 bits a word */

	H_PURBASE       = 0x8000,
	H_PURSTRIDE     = 0x8004,
	H_COEFFRBASE    = 0x8008,
	H_COEFFRSTRIDE  = 0x800c,
	H_NUMROWS       = 0x8010,       /* starts phase 2 */
	H_CONFIG2       = 0x8014,
	H_OUTYBASE      = 0x8018,
	H_OUTYSTRIDE    = 0x801c,
	H_OUTCBASE      = 0x8020,
	H_OUTCSTRIDE    = 0x8024,
	H_STATUS2       = 0x8028,
	H_FRAMESIZE     = 0x802c,
	H_MVBASE        = 0x8030,
	H_MVSTRIDE      = 0x8034,
	H_COLBASE       = 0x8038,
	H_COLSTRIDE     = 0x803c,
	H_CURRPOC       = 0x8040,
	H_REFERENCE     = 0x9000,       /* 16 of: luma, its stride, chroma, its stride */

	H_CONTEXT_COUNT = 154,
	H_FACTOR_BYTES  = 4064,
	H_KEEP          = 20 << 12 | 20 << 6,   /* H_TRANSFER */
	H_TAKE_BACK     = 20 << 12 | 20,
	H_COEFF_FULL    = 8,            /* H_STATUS after phase 1: its memory was too small */
	H_PU_FULL       = 16,
};
#endif
