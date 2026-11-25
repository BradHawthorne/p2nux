/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/* The transmitter's PIO words, from fruitjam_sd_tx.pio; the count arrives as the first FIFO word */
#ifndef FRUITJAM_SD_TX_INSTR_H
#define FRUITJAM_SD_TX_INSTR_H
#include <linux/types.h>

#define FRUITJAM_SD_TX_WRAP_TARGET 0
#define FRUITJAM_SD_TX_WRAP 6
#define FRUITJAM_SD_TX_INSTR_COUNT 7
#define FRUITJAM_SD_TX_OFFSET_PARK 6u
#define FRUITJAM_SD_TX_FRAME_NIBBLES 1042u
#define FRUITJAM_SD_TX_FRAME_WORDS 131u

static const u16 fruitjam_sd_tx_instr[FRUITJAM_SD_TX_INSTR_COUNT] = {
	0xe08f, /* set pindirs, 15 side 0 */
	0x6020, /* out x, 32 side 0 — count from FIFO (autopull) */
	0x6004, /* out pins, 4 side 0 */
	0xa042, /* nop side 0 */
	0x1142, /* jmp x--, 2 side 1 [1] — JMP relocates with program offset */
	0xe180, /* set pindirs, 0 side 0 [1] */
	0x0006  /* jmp park (6) side 0 — JMP relocates */
};

/* The transmitter for `low` + `high` cycles a bit: data changes as the clock falls (setup low, hold high) */
static inline unsigned int fruitjam_sd_tx_build(u16 *out, unsigned int low, unsigned int high)
{
	if (low < 2 || low > 17 || high < 1 || high > 16)
		return 0;
	out[0] = 0xe08f;				/* set pindirs, 15 side 0 */
	out[1] = 0x6020;				/* out x, 32 side 0: the count, from the FIFO */
	out[2] = (u16)(0x6004 | (low - 2) << 8);	/* out pins, 4 side 0 [low - 2] */
	out[3] = 0xa042;				/* nop side 0 */
	out[4] = (u16)(0x1042 | (high - 1) << 8);	/* jmp x--, 2 side 1 [high - 1] */
	out[5] = 0xe180;				/* set pindirs, 0 side 0 [1] */
	out[6] = 0x0006;				/* jmp park side 0 */
	return FRUITJAM_SD_TX_INSTR_COUNT;
}
#endif
