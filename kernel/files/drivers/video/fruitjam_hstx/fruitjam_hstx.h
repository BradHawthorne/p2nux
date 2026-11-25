/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * Fruit Jam HSTX GREY4 scanout: the pure C part (modes, command lists, the
 * frame table, the expander register words, test patterns). No hardware
 * access; shared by the kernel driver and the host tests.
 *
 * Fixed clock: clk_hstx = clk_sys = 324 MHz, DDR, 10 bits per pixel per
 * lane, so the pixel clock is 64.8 MHz for every mode here.
 */
#ifndef FJ_HSTX_H
#define FJ_HSTX_H

#ifdef __KERNEL__
#include <linux/types.h>
#else
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
#endif

#define FJ_HSTX_PIXEL_HZ	64800000u
#define FJ_HSTX_BPP		4u
#define FJ_HSTX_LEVELS		16u
#define FJ_HSTX_PX_PER_WORD	8u

struct fj_hstx_mode {
	const char *name;
	u16 h_active, h_front, h_sync, h_back;
	u16 v_active, v_front, v_sync, v_back;
};

/* 1280x720 reduced blanking (1440x750, 60.00 Hz) and 1024x768 DMT (1344x806, 59.82 Hz). */
extern const struct fj_hstx_mode fj_hstx_720p_rb;
extern const struct fj_hstx_mode fj_hstx_1024x768;

static inline unsigned int fj_hstx_h_total(const struct fj_hstx_mode *m)
{
	return (unsigned int)m->h_active + m->h_front + m->h_sync + m->h_back;
}

static inline unsigned int fj_hstx_v_total(const struct fj_hstx_mode *m)
{
	return (unsigned int)m->v_active + m->v_front + m->v_sync + m->v_back;
}

/* Refresh in millihertz; hblank in nanoseconds; plane geometry. */
unsigned int fj_hstx_refresh_millihz(const struct fj_hstx_mode *m);
unsigned int fj_hstx_hblank_ns(const struct fj_hstx_mode *m);
static inline unsigned int fj_hstx_pitch(const struct fj_hstx_mode *m)
{
	return m->h_active / 2u;
}
static inline unsigned int fj_hstx_words_per_line(const struct fj_hstx_mode *m)
{
	return m->h_active / FJ_HSTX_PX_PER_WORD;
}
static inline unsigned int fj_hstx_plane_bytes(const struct fj_hstx_mode *m)
{
	return fj_hstx_pitch(m) * (unsigned int)m->v_active;
}

/*
 * The expander for GREY4: every lane takes the same 4-bit field (NBITS 3,
 * ROT 28: rotate left 4), 8 pixels per 32-bit word, low nibble first.
 * Level v drives the lane with v << 4, so white is 0xF0 (94 %).
 */
#define FJ_HSTX_EXPAND_TMDS	0x007c7c7cu
#define FJ_HSTX_EXPAND_SHIFT	0x08040100u	/* ENC_N_SHIFTS 8, ENC_SHIFT 4, RAW_N_SHIFTS 1 */
#define FJ_HSTX_CSR		0x50050203u	/* CLKDIV 5, N_SHIFTS 5, SHIFT 2, EXPAND_EN, EN */

/* FIFO command words: opcode in bits 15:12, count in 11:0. */
#define FJ_HSTX_CMD_RAW		(0x0u << 12)
#define FJ_HSTX_CMD_RAW_REPEAT	(0x1u << 12)
#define FJ_HSTX_CMD_TMDS	(0x2u << 12)
#define FJ_HSTX_CMD_NOP		(0xfu << 12)

/* TMDS control symbols (DVI 1.0), three per RAW word; lane 0 carries {VSYNC, HSYNC}. */
#define FJ_TMDS_CTRL_00	0x354u
#define FJ_TMDS_CTRL_01	0x0abu
#define FJ_TMDS_CTRL_10	0x154u
#define FJ_TMDS_CTRL_11	0x2abu
#define FJ_HSTX_SYNC(l0)	((l0) | (FJ_TMDS_CTRL_00 << 10) | (FJ_TMDS_CTRL_00 << 20))
#define FJ_HSTX_SYNC_V0_H0	FJ_HSTX_SYNC(FJ_TMDS_CTRL_00)
#define FJ_HSTX_SYNC_V0_H1	FJ_HSTX_SYNC(FJ_TMDS_CTRL_01)
#define FJ_HSTX_SYNC_V1_H0	FJ_HSTX_SYNC(FJ_TMDS_CTRL_10)
#define FJ_HSTX_SYNC_V1_H1	FJ_HSTX_SYNC(FJ_TMDS_CTRL_11)

/*
 * Per-line command lists (sync polarity negative: V1/H1 is idle). The two
 * NOPs in the active list are load-bearing: without them the expander runs
 * the line 2.3x fast.
 */
#define FJ_HSTX_BLANK_WORDS	6u
#define FJ_HSTX_ACTIVE_WORDS	9u

struct fj_hstx_lists {
	u32 vblank_off[FJ_HSTX_BLANK_WORDS];	/* front porch, sync, back+active; vsync idle */
	u32 vblank_on[FJ_HSTX_BLANK_WORDS];	/* the same with vsync asserted */
	u32 vactive[FJ_HSTX_ACTIVE_WORDS];	/* porches, sync, NOPs, then TMDS h_active */
};

void fj_hstx_build_lists(const struct fj_hstx_mode *m, struct fj_hstx_lists *l);

/*
 * The frame table: one four-word entry per list and per row, {ctrl, fifo,
 * count, source}, which the command DMA channel writes onto the pixel
 * channel's AL3 block (CTRL, WRITE_ADDR, TRANS_COUNT, READ_ADDR_TRIG). Every
 * list entry carries ctrl_line and every row ctrl_row (the sniffed one, so the
 * CRC is of the plane alone); the last row carries ctrl_last, whose chain
 * closes the frame loop through the restart channel and whose completion is
 * the frame interrupt. Nothing on the CPU is in the loop, so latency cannot
 * starve the FIFO between frames (which is what a null-trigger reload does
 * under Linux), and no entry is empty (RP2350 erratum E8 is about zero-length
 * chained transfers).
 */
#define FJ_HSTX_ENTRY_WORDS	4u
#define FJ_HSTX_TABLE_WORDS(m)	(((unsigned int)(m)->v_active * 2u + \
				  (unsigned int)(m)->v_front + (m)->v_sync + (m)->v_back) * FJ_HSTX_ENTRY_WORDS)
#define FJ_HSTX_TABLE_MAX	6400u

struct fj_hstx_table_env {
	u32 plane;
	unsigned int pitch;
	u32 vblank_off, vblank_on, vactive;	/* list addresses */
	u32 fifo;				/* the HSTX FIFO data register */
	u32 ctrl_line, ctrl_row, ctrl_last;	/* pixel-channel control words: lists, rows, the last row */
};

/* Index of row r's source word in the table: the scanout's scroll rewrites these. */
static inline unsigned int fj_hstx_row_source_index(const struct fj_hstx_mode *m, unsigned int r)
{
	return ((unsigned int)m->v_front + m->v_sync + m->v_back + 2u * r + 1u) * FJ_HSTX_ENTRY_WORDS + 3u;
}

/*
 * Point the table's row sources at the plane scrolled by `top` rows: row r shows plane row (r + top) mod v_active.
 * One modulo, then a walk - the sources are every two entries from row 0's, the address a pitch a row, wrapping
 * once - where a divide and a multiply a row took ~35-45 us with interrupts off (the spot check, K7 lap 6).
 */
void fj_hstx_scroll_table(const struct fj_hstx_mode *m, u32 *table, u32 plane, unsigned int top);

/* Returns words written, or 0 if the mode is unsound or the table does not fit. */
unsigned int fj_hstx_build_table(const struct fj_hstx_mode *m, const struct fj_hstx_table_env *e,
			     u32 *table, unsigned int max_words);

/* Modes the engine refuses: RAW_REPEAT needs counts of 2..4095, and known-good sinks want h_front >= 16. */
bool fj_hstx_mode_ok(const struct fj_hstx_mode *m);

/* Test patterns into a 4bpp plane, little-endian nibbles. */
enum fj_hstx_pattern { FJ_HSTX_PAT_RAMP, FJ_HSTX_PAT_BARS, FJ_HSTX_PAT_CHECKER, FJ_HSTX_PAT_LEVEL, FJ_HSTX_PAT_FINE };
void fj_hstx_fill(u8 *plane, const struct fj_hstx_mode *m, enum fj_hstx_pattern p, unsigned int arg);

static inline void fj_hstx_put(u8 *plane, unsigned int pitch, unsigned int x, unsigned int y, unsigned int level)
{
	u8 *b = plane + y * pitch + x / 2u;

	*b = (x & 1u) ? (u8)((*b & 0x0fu) | (level << 4)) : (u8)((*b & 0xf0u) | (level & 0x0fu));
}

#endif
