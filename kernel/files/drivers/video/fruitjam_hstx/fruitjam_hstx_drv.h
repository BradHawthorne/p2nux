/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/* Kernel interface of the Fruit Jam HSTX GREY4 scanout driver (fruitjam_hstx_drv.c). */
#ifndef FJ_HSTX_DRV_H
#define FJ_HSTX_DRV_H

#include <linux/types.h>
#include "fruitjam_hstx.h"

struct fj_hstx_stats {
	u32 frames;		/* seeded from the monotonic tick at start, then one per frame */
	u32 fifo_empty_at_irq;	/* FIFO already empty when the frame ended (late reload proxy) */
	u32 fifo_overflow;	/* FIFO write overflows (WOF), cleared as counted */
	u32 crc;		/* DMA sniffer CRC32 of the last frame's stream */
	u32 table_words;
	u32 scrolls;		/* row-source rewrites applied in the frame interrupt */
	u32 scroll_cycles;	/* DWT cycles of the last rewrite */
	u32 scroll_max;		/* the longest of those */
	/* CPU cycles between frame interrupts (clk_sys = 5 x the pixel clock, so 5,400,000 a 720p frame): the sum
	 * less 5,400,000 per frame is the time the raster stalled; min and max carry the interrupt's latency too. */
	u64 cyc_sum;
	u32 cyc_frames, cyc_min, cyc_max;
};

int fj_hstx_start(const struct fj_hstx_mode *m);
void fj_hstx_stop(void);
const struct fj_hstx_mode *fj_hstx_mode(void);	/* NULL when stopped */
u8 *fj_hstx_plane(void);
void fj_hstx_get_stats(struct fj_hstx_stats *out);
/* The count FJ_DISPLAY_INFO reports: frames while scanning, else the monotonic tick. */
u32 fj_hstx_tick(void);
/* Show plane line `top` at display line 0. The frame interrupt rewrites the row sources (no pixels move). */
void fj_hstx_set_scroll(unsigned int top);
void fj_hstx_set_scroll_panic(unsigned int top);	/* the same without waiting for the lock */
/* The display console (fruitjam_hstx_con.c): keys become tty input. */
void fj_hstx_con_input(const u8 *keys, size_t n);
bool fj_hstx_con_ready(void);	/* the tty exists; input may be pushed */
/* Console rendering: bytes per locked chunk (0 = a whole write at once), the longest locked stretch. */
#define FJ_HSTX_CON_CHUNK	32u
void fj_hstx_con_emit_stats(unsigned int *chunk, u32 *max_ns, u32 *calls);
void fj_hstx_con_emit_config(unsigned int chunk);
void fj_hstx_con_state(unsigned int *top, unsigned int *x, unsigned int *y);
/* A display owner (a program that maps the plane) hides the console, and gives it back. */
bool fj_hstx_con_claim(void);		/* false: no cell model, the console cannot be restored */
void fj_hstx_con_release(void);	/* repaint row by row, then point the scanout at the console */
void fj_hstx_con_panic_restore(void);	/* the same at once, without locks */
bool fj_hstx_display_claimed(void);	/* keyboard input is the owner's, not the console tty's */
struct fj_hstx_display_state {
	bool claimed;
	int owner_pid;
	u32 claims, releases, panic_restores, refused;
};
void fj_hstx_display_state(struct fj_hstx_display_state *out);

/*
 * A scanout in place of the GREY4 frame table, for a caller that builds its own frames (none in this tree). While set
 * it owns the table's SRAM: the frame interrupt hands it each frame's scroll instead of rewriting the table, and the
 * driver stops it before it rewrites that SRAM (a stop, a start, a fallback). Its callbacks run under the driver's
 * lock with interrupts off and must not call back into the driver.
 */
struct fj_hstx_alt {
	u32 expand_tmds, expand_shift;	/* the expander for its pixels */
	/* its frame into the table's SRAM: the 1 KiB-aligned 256-pointer ring the restart channel walks, or 0 */
	u32 (*build)(const struct fj_hstx_mode *m, const struct fj_hstx_table_env *e, u32 *region, unsigned int bytes,
		     void *data);
	bool (*frame)(unsigned int top, void *data);	/* each frame end, the scroll to show; false: back to GREY4 */
	void (*stop)(void *data);	/* stop writing the table's SRAM, now */
	void *data;
};
/* Switch the scanout to alt, or back to the table (NULL); -ENODEV when not scanning, -EINVAL if build refuses. */
int fj_hstx_set_alt(const struct fj_hstx_alt *alt);

/* Dev knob support. */
void fj_hstx_debug_regs(u32 *out, unsigned int n);
/* Halt and re-enable the HSTX shifter only (CSR), leaving DMA, table and plane alone. */
/* CPU CRC32 (the sniffer's form) over the rows in table order: bytes in memory order and byte-swapped. */
void fj_hstx_debug_row_crc(u32 *mem_order, u32 *swapped);

#endif
