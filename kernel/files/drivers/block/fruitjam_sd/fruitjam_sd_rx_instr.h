/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * The receiver's PIO words, assembled from fruitjam_sd_rx.pio (tools/tests/fruitjam_sd/; the program's subset of
 * pioasm 2.2.0's encoding): pio_model.py there assembles the .pio and compares.
 */
#ifndef FRUITJAM_SD_RX_INSTR_H
#define FRUITJAM_SD_RX_INSTR_H
#include <linux/types.h>

#define FRUITJAM_SD_RX_WRAP_TARGET 3
#define FRUITJAM_SD_RX_WRAP 11
#define FRUITJAM_SD_RX_INSTR_COUNT 12

static const u16 fruitjam_sd_rx_instr[FRUITJAM_SD_RX_INSTR_COUNT] = {
	0xb042,
	0x10c3,
	0x0100,
	0xa141,
	0xb042,
	0x10c7,
	0x0108,
	0x0104,
	0xb042,
	0x5004,
	0x0188,
	0x8020
};

/*
 * X is a block's nibbles less one, 1040, and PIO's SET reaches 31: the engine builds the constant through the
 * ISR before the SM runs (fj_hw_prepare). mov isr, null empties the ISR and its shift count; set x, 1; in x, 6;
 * in x, 5 leave bits 21 and 27 set (eleven bits in, below the autopush threshold), and mov x, ::isr reverses
 * them into bits 10 and 4. The restart that follows clears the ISR; X keeps its value.
 *
 * The first instruction is what the board showed: a stream stops the SM inside the block after its
 * last, with the ISR part full, and the restart that would clear it comes after these words. Without the
 * mov, the count left over carried the in instructions past 32 bits, so the autopush put a stale word in the
 * FIFO and X came out wrong: the first stream after boot read clean, and every stream after it failed its
 * first block's CRC with a capture of 23 us, shorter than a block takes on the wire.
 */
#define FRUITJAM_SD_RX_X_COUNT 5
static const u16 fruitjam_sd_rx_x_instr[FRUITJAM_SD_RX_X_COUNT] = { 0xa0c3, 0xe021, 0x4026, 0x4025, 0xa036 };
/*
 * The same five-word shape for a 64-byte status block (CMD6's): 128 data nibbles, 16 CRC
 * nibbles and the end bit, so X = 144 - set x, 1; in x, 3; in x, 5 where the block's are in x, 6; in x, 5. The
 * receiver then pushes 19 words, the last holding the end bit alone (pio_model.py executes both).
 */
#define FRUITJAM_SD_RX_STATUS_NIBBLES 145
#define FRUITJAM_SD_RX_STATUS_WORDS 19
static const u16 fruitjam_sd_rx_x_status_instr[FRUITJAM_SD_RX_X_COUNT] = { 0xa0c3, 0xe021, 0x4023, 0x4025, 0xa036 };

/*
 * The receiver built for any bit timing: a bit of `period` PIO cycles, `high` of them with the clock
 * high, each loop's test `sample` cycles after the rise. The words above are the build of 4, 2 and 1 run at divider
 * 3.25; high speed runs builds at divider 1, a cycle 3.09 ns, so the board can be trained across the eye a card's
 * timing leaves. A test in the low phase takes each clock one word more: 12 words, or 15. With push_after the data
 * loop pushes after its sample (push iffull block, autopush off: one word more), so a full FIFO stalls the push with
 * the sample taken - the datasheet leaves open when a stalled autopushing IN samples, and at high speed the card
 * changes its data while the clock is held. pio_model.py executes every build against a high-speed card, and
 * builds.c holds the builds to its assembler.
 */
#define FRUITJAM_SD_RX_BUILD_MAX 16
#define FJ_SD_RX_WORD(op, side, delay) ((u16)((op) | (side) << 12 | (delay) << 8))

/* One SD clock: the rise, the test `sample` cycles after it, then the low phase's `nlow` instructions. */
static inline unsigned int fruitjam_sd_rx_clock(u16 *w, unsigned int period, unsigned int high,
						unsigned int sample, u16 test, const u16 *low, unsigned int nlow)
{
	unsigned int k = 0, i;

	if (sample < high) {
		w[k++] = FJ_SD_RX_WORD(0xa042, 1, sample - 1);			/* nop: the rise */
		w[k++] = FJ_SD_RX_WORD(test, 1, high - sample - 1);
		w[k++] = FJ_SD_RX_WORD(low[0], 0, period - high - nlow);
	} else {
		w[k++] = FJ_SD_RX_WORD(0xa042, 1, high - 1);
		if (sample > high)
			w[k++] = FJ_SD_RX_WORD(0xa042, 0, sample - high - 1);
		w[k++] = FJ_SD_RX_WORD(test, 0, period - sample - 1 - nlow);
		w[k++] = FJ_SD_RX_WORD(low[0], 0, 0);
	}
	for (i = 1; i < nlow; ++i)
		w[k++] = FJ_SD_RX_WORD(low[i], 0, 0);
	return k;
}

/* The program's words into out (FRUITJAM_SD_RX_BUILD_MAX of room), its wrap offsets; 0 for a timing it cannot keep. */
static inline unsigned int fruitjam_sd_rx_build(u16 *out, unsigned int period, unsigned int high,
						unsigned int sample, bool push_after, unsigned int *wrap_target,
						unsigned int *wrap)
{
	unsigned int n = sample > high ? 4 : 3, idle = n, start = n + 1, still = 2 * n + 1, data = 2 * n + 2, k;
	unsigned int rest = sample < high ? period - high - 1 : 0;	/* the low phase a taken test leaves */
	unsigned int room = period - 2 - (push_after && sample >= high);
	u16 lows[2];

	if (period > 18 || high < 2 || high + 2 > period || !sample || sample > room)
		return 0;
	lows[0] = 0x0000;								/* jmp wait_idle */
	fruitjam_sd_rx_clock(out, period, high, sample, 0x00c0 | idle, lows, 1);		/* jmp pin, idle_seen */
	out[idle] = FJ_SD_RX_WORD(0xa041, 0, rest);					/* mov y, x */
	lows[0] = data;									/* jmp sample */
	fruitjam_sd_rx_clock(out + start, period, high, sample, 0x00c0 | still, lows, 1);	/* jmp pin, still_idle */
	out[still] = FJ_SD_RX_WORD(start, 0, rest);					/* jmp wait_start */
	lows[0] = push_after ? 0x8060 : 0x0080 | data;					/* push iffull block, or jmp y-- */
	lows[1] = 0x0080 | data;							/* jmp y--, sample */
	k = data + fruitjam_sd_rx_clock(out + data, period, high, sample, 0x4004, lows, push_after ? 2 : 1);
	out[k] = FJ_SD_RX_WORD(0x8020, 0, 0);						/* push block */
	*wrap_target = idle;
	*wrap = k;
	return k + 1;
}
#endif
