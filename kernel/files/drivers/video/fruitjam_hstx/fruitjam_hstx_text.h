/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * A text layer over a GREY4 plane: cells of one glyph, a cursor, and a
 * scroll that never moves pixels. The plane is a ring of lines; scrolling
 * advances `top` by one glyph height, clears the row that became the bottom,
 * and asks the scanout (through the callback) to show plane line `top` at
 * display line 0. A VT100 subset is understood — ESC c, CSI J/K (erase),
 * CSI H/f and A/B/C/D (cursor), CSI m (0 normal, 7 inverse), CSI s/u — and
 * every other sequence is swallowed rather than printed. Pure C,
 * host-tested; the kernel console and tty are the callers (fruitjam_hstx_con.c).
 *
 * The text is also kept as cells (a char and an inverse bit each), stored
 * in the same ring order as the plane lines: cell row k is always plane
 * line k * glyph_h, whatever `top` is. While hidden (a userspace owner has
 * the plane), writes change only the cells and the scroll callback is not
 * called; showing again repaints ring rows from the cells, one row at a
 * time if the caller wants to bound its locked stretches, and a scroll in
 * between does not disturb the repaint. The plane height must be a whole
 * number of glyph rows.
 *
 * A second mode exists for a window inside a larger plane
 * (fj_text_init_window): the scanout's `top` is one register for the whole
 * display, so only one text layer can scroll by remapping lines. A window
 * keeps the same cell ring but draws row r at its own line r * glyph_h, and
 * a scroll therefore redraws the window instead of moving a register. The
 * two costs are the point: remap is free and whole-screen, redraw is
 * rows * cols glyphs and local.
 */
#ifndef FJ_HSTX_TEXT_H
#define FJ_HSTX_TEXT_H

#include "fruitjam_hstx.h"	/* u8/u32 on the host and in the kernel */

struct fj_text {
	u8 *plane;
	unsigned int pitch, width, height;	/* plane geometry in pixels; height is the ring */
	const u8 *font;			/* 256 glyphs, glyph_h rows of one byte each, MSB is the left pixel */
	unsigned int glyph_h;
	unsigned int cols, rows;
	unsigned int x, y;			/* cursor, in cells */
	unsigned int top;			/* plane line shown at display line 0 (cell_top * glyph_h) */
	unsigned int cell_top;		/* ring row shown at display row 0 */
	u16 *cells;			/* rows * cols, ring order; NULL: no cell model */
	bool hidden;			/* cells only: the plane belongs to someone else */
	bool dirty_all;			/* hidden: every displayed row needs a flush */
	bool has_dirty;			/* hidden: dirty_y0..dirty_y1 is live */
	unsigned int dirty_y0, dirty_y1;	/* half-open displayed-row range */
	bool remap;			/* true: the scanout shows line `top` first; false: a window redraws */
	u16 nib[16];			/* four glyph bits -> four GREY4 pixels, left in the low nibble */
	u16 nib_inv[16];		/* the same, inverse video */
	bool inverse;
	unsigned int esc;			/* 0 text, 1 after ESC, 2 inside CSI */
	unsigned int nparams, params[4];
	bool priv;			/* CSI ? ... : private, ignored */
	unsigned int saved_x, saved_y;
	void (*scroll)(void *ctx, unsigned int top);
	void *ctx;
};

/*
 * A glyph row byte as eight GREY4 pixels: its high nibble the left four, from the 16-entry tables (K7 lap 6, the
 * spot check: 64 B an instance where two 256-word tables took 2 KiB).
 */
static inline u32 fj_text_word(const u16 *nib, unsigned int byte)
{
	return nib[(byte >> 4) & 15u] | (u32)nib[byte & 15u] << 16;
}

#define FJ_TEXT_CELL_INVERSE	0x100u

/* cells: rows * cols entries (height / glyph_h by width / 8), or NULL for none. */
void fj_text_init(struct fj_text *t, u8 *plane, unsigned int pitch, unsigned int width, unsigned int height,
		  const u8 *font, unsigned int glyph_h, unsigned int fg, unsigned int bg, u16 *cells,
		  void (*scroll)(void *ctx, unsigned int top), void *ctx);

/*
 * A window at (x0, y0) of w x h pixels inside a plane of `pitch` bytes: cells as usual, but no
 * scroll callback and no line remapping, so scrolling redraws. x0 and w must be whole cells (8
 * pixels, one 32-bit store) and h a whole number of glyph rows; false if they are not.
 */
bool fj_text_init_window(struct fj_text *t, u8 *plane, unsigned int pitch, unsigned int x0, unsigned int y0,
			 unsigned int w, unsigned int h, const u8 *font, unsigned int glyph_h, unsigned int fg,
			 unsigned int bg, u16 *cells);
void fj_text_clear(struct fj_text *t);
void fj_text_putc(struct fj_text *t, char c);
void fj_text_write(struct fj_text *t, const char *s, unsigned int n);

/* Stop drawing: writes update only the cells. False without a cell model. */
bool fj_text_hide(struct fj_text *t);
/* Draw again from now on; the caller repaints the ring rows and then points the scanout at `top`. */
void fj_text_show(struct fj_text *t);
/* Redraw ring row k (plane lines k * glyph_h ...) from its cells. Remapping layers only. */
void fj_text_repaint_ring_row(struct fj_text *t, unsigned int k);
/* Redraw displayed row r from its cells, wherever this layer puts it. */
void fj_text_repaint_row(struct fj_text *t, unsigned int r);
/* fj_text_show, every ring row, then the scroll callback: all at once (a panic, the host). */
void fj_text_show_all(struct fj_text *t);
/* Show and repaint only rows dirtied while hidden; one paint_batches++. */
void fj_text_flush_dirty(struct fj_text *t);
/* Draw the cell under the cursor inverted (on) or as stored (off); the cells do not change. Needs cells. */
void fj_text_cursor(struct fj_text *t, bool on);

/*
 * One cell at (x, y): stored and drawn, with no cursor movement, no wrap and no scroll. Chrome - a
 * heading, a status bar, a menu frame - is placed, not typed, and the last cell of a row must not
 * start a new line. Out of range is ignored.
 */
void fj_text_put_at(struct fj_text *t, unsigned int x, unsigned int y, unsigned char c, bool inverse);


/* Process-wide paint counters: plane glyph draws, row repaints, and batched flushes. */
void fj_text_stats_reset(void);
void fj_text_stats_get(unsigned long *draws, unsigned long *row_repaints, unsigned long *batches);

/* The line of this layer's plane that holds displayed row r's first glyph line. */
static inline unsigned int fj_text_line(const struct fj_text *t, unsigned int r)
{
	return t->remap ? (t->top + r * t->glyph_h) % t->height : r * t->glyph_h;
}

#endif
