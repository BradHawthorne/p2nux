// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* The text layer over a GREY4 plane (fruitjam_hstx_text.h). Pure C, host-tested. */
#define pr_fmt(fmt) "fruitjam-hstx: " fmt

#include "fruitjam_hstx_text.h"

static unsigned long fj_text_stat_draws;
static unsigned long fj_text_stat_row_repaints;
static unsigned long fj_text_stat_batches;

void fj_text_stats_reset(void)
{
	fj_text_stat_draws = 0;
	fj_text_stat_row_repaints = 0;
	fj_text_stat_batches = 0;
}

void fj_text_stats_get(unsigned long *draws, unsigned long *row_repaints, unsigned long *batches)
{
	if (draws)
		*draws = fj_text_stat_draws;
	if (row_repaints)
		*row_repaints = fj_text_stat_row_repaints;
	if (batches)
		*batches = fj_text_stat_batches;
}

/* Four glyph bits become four nibbles, the left pixel (bit 3) in the low nibble (fj_hstx_put). */
static u16 fj_text_expand4(unsigned int bits, unsigned int fg, unsigned int bg)
{
	u16 w = 0;
	unsigned int i;

	for (i = 0; i < 4; i++)
		w |= (u16)((((bits >> (3 - i)) & 1u) ? fg : bg) << (4 * i));
	return w;
}

/* The plane line `line` (any count of lines on) as its row's address. */
static u8 *fj_text_row(const struct fj_text *t, unsigned int line)
{
	return t->plane + (line % t->height) * t->pitch;
}

/* The next line's address, wrapping once at the plane's end. */
static u8 *fj_text_next(const struct fj_text *t, u8 *row)
{
	row += t->pitch;
	return row == t->plane + t->height * t->pitch ? t->plane : row;
}

void fj_text_init(struct fj_text *t, u8 *plane, unsigned int pitch, unsigned int width, unsigned int height,
		  const u8 *font, unsigned int glyph_h, unsigned int fg, unsigned int bg, u16 *cells,
		  void (*scroll)(void *ctx, unsigned int top), void *ctx)
{
	unsigned int b, i;

	t->plane = plane;
	t->pitch = pitch;
	t->width = width;
	t->height = height;
	t->font = font;
	t->glyph_h = glyph_h;
	t->cols = width / 8;
	t->rows = height / glyph_h;
	t->x = t->y = t->top = t->cell_top = 0;
	t->cells = cells;
	t->hidden = false;
	t->dirty_all = false;
	t->has_dirty = false;
	t->dirty_y0 = t->dirty_y1 = 0;
	t->remap = true;
	if (cells)
		for (i = 0; i < t->rows * t->cols; i++)
			cells[i] = ' ';
	t->scroll = scroll;
	t->ctx = ctx;
	t->inverse = false;
	t->esc = 0;
	t->nparams = 0;
	t->priv = false;
	t->saved_x = t->saved_y = 0;
	for (b = 0; b < 16; b++) {
		t->nib[b] = fj_text_expand4(b, fg & 0x0fu, bg & 0x0fu);
		t->nib_inv[b] = fj_text_expand4(b, bg & 0x0fu, fg & 0x0fu);
	}
}

bool fj_text_init_window(struct fj_text *t, u8 *plane, unsigned int pitch, unsigned int x0, unsigned int y0,
			 unsigned int w, unsigned int h, const u8 *font, unsigned int glyph_h, unsigned int fg,
			 unsigned int bg, u16 *cells)
{
	if ((x0 & 7u) || (w & 7u) || !w || !h || h % glyph_h)
		return false;	/* a window is whole cells: one 32-bit store per glyph row */
	fj_text_init(t, plane + y0 * pitch + x0 / 2u, pitch, w, h, font, glyph_h, fg, bg, cells,
		     NULL, NULL);
	t->remap = false;	/* one scanout register, one remapping layer: a window redraws */
	return true;
}

static unsigned int fj_text_ring_row(const struct fj_text *t, unsigned int r)
{
	return (t->cell_top + r) % t->rows;
}

static void fj_text_set_cells(struct fj_text *t, unsigned int r, unsigned int x0, unsigned int x1, u16 v)
{
	u16 *row;
	unsigned int c;

	if (!t->cells)
		return;
	row = t->cells + fj_text_ring_row(t, r) * t->cols;
	for (c = x0; c < x1 && c < t->cols; c++)
		row[c] = v;
}

static void fj_text_mark_dirty(struct fj_text *t, unsigned int y)
{
	if (!t->hidden || y >= t->rows)
		return;
	if (t->dirty_all)
		return;
	if (!t->has_dirty) {
		t->dirty_y0 = y;
		t->dirty_y1 = y + 1u;
		t->has_dirty = true;
		return;
	}
	if (y < t->dirty_y0)
		t->dirty_y0 = y;
	if (y + 1u > t->dirty_y1)
		t->dirty_y1 = y + 1u;
}

static void fj_text_mark_dirty_all(struct fj_text *t)
{
	if (!t->hidden)
		return;
	t->dirty_all = true;
	t->has_dirty = true;
	t->dirty_y0 = 0;
	t->dirty_y1 = t->rows;
}

/* A blank row: background in the plane (unless hidden), spaces in the cells. */
static void fj_text_fill_row(struct fj_text *t, unsigned int r, u32 word)
{
	unsigned int line = fj_text_line(t, r), i, c;
	u8 *row;

	fj_text_set_cells(t, r, 0, t->cols, ' ');
	if (t->hidden) {
		fj_text_mark_dirty(t, r);
		return;
	}
	for (i = 0, row = fj_text_row(t, line); i < t->glyph_h; i++, row = fj_text_next(t, row)) {
		u32 *p = (u32 *)row;

		for (c = 0; c < t->cols; c++)
			p[c] = word;
	}
}

void fj_text_clear(struct fj_text *t)
{
	unsigned int r;

	for (r = 0; r < t->rows; r++)
		fj_text_fill_row(t, r, fj_text_word(t->nib, 0));
	t->x = t->y = 0;
}


/* One glyph at plane line `line`, column x. */
static void fj_text_draw(struct fj_text *t, unsigned int line, unsigned int x, unsigned char c, bool inverse)
{
	const u8 *g = t->font + (unsigned int)c * t->glyph_h;
	const u16 *nib = inverse ? t->nib_inv : t->nib;
	u8 *row = fj_text_row(t, line);
	unsigned int i;

	fj_text_stat_draws++;
	for (i = 0; i < t->glyph_h; i++, row = fj_text_next(t, row))
		*(u32 *)(row + x * 4u) = fj_text_word(nib, g[i]);
}

static void fj_text_glyph(struct fj_text *t, unsigned int x, unsigned int y, unsigned char c)
{
	fj_text_set_cells(t, y, x, x + 1, (u16)(c | (t->inverse ? FJ_TEXT_CELL_INVERSE : 0u)));
	if (!t->hidden)
		fj_text_draw(t, fj_text_line(t, y), x, c, t->inverse);
	else
		fj_text_mark_dirty(t, y);
}

/* Erase cells [x0, x1) of row y to the background. */
static void fj_text_erase(struct fj_text *t, unsigned int y, unsigned int x0, unsigned int x1)
{
	unsigned int line = fj_text_line(t, y), i, c;
	u32 bg = fj_text_word(t->nib, 0);
	u8 *row;

	fj_text_set_cells(t, y, x0, x1, ' ');
	if (t->hidden) {
		fj_text_mark_dirty(t, y);
		return;
	}
	for (i = 0, row = fj_text_row(t, line); i < t->glyph_h; i++, row = fj_text_next(t, row)) {
		u32 *p = (u32 *)row;

		for (c = x0; c < x1 && c < t->cols; c++)
			p[c] = bg;
	}
}

static unsigned int param(const struct fj_text *t, unsigned int i, unsigned int dflt)
{
	return (i < t->nparams && t->params[i]) ? t->params[i] : dflt;
}

/* The final byte of a CSI sequence. */
static void fj_text_csi(struct fj_text *t, unsigned char c)
{
	unsigned int n = param(t, 0, 1), r;

	if (t->priv)
		return;		/* CSI ? ... h/l: modes we do not have */
	switch (c) {
	case 'J':
		n = param(t, 0, 0);
		if (n == 2 || n == 3) {
			fj_text_clear(t);
		} else if (n == 0) {
			fj_text_erase(t, t->y, t->x, t->cols);
			for (r = t->y + 1; r < t->rows; r++)
				fj_text_erase(t, r, 0, t->cols);
		} else if (n == 1) {
			for (r = 0; r < t->y; r++)
				fj_text_erase(t, r, 0, t->cols);
			fj_text_erase(t, t->y, 0, t->x + 1);
		}
		break;
	case 'K':
		n = param(t, 0, 0);
		if (n == 0)
			fj_text_erase(t, t->y, t->x, t->cols);
		else if (n == 1)
			fj_text_erase(t, t->y, 0, t->x + 1);
		else if (n == 2)
			fj_text_erase(t, t->y, 0, t->cols);
		break;
	case 'H':
	case 'f':
		t->y = param(t, 0, 1) - 1;
		t->x = param(t, 1, 1) - 1;
		if (t->y >= t->rows)
			t->y = t->rows - 1;
		if (t->x >= t->cols)
			t->x = t->cols - 1;
		break;
	case 'A':
		t->y = t->y > n ? t->y - n : 0;
		break;
	case 'B':
		t->y = t->y + n < t->rows ? t->y + n : t->rows - 1;
		break;
	case 'C':
		t->x = t->x + n < t->cols ? t->x + n : t->cols - 1;
		break;
	case 'D':
		t->x = t->x > n ? t->x - n : 0;
		break;
	case 'm':
		if (!t->nparams)
			t->inverse = false;
		for (r = 0; r < t->nparams; r++) {
			if (t->params[r] == 0)
				t->inverse = false;
			else if (t->params[r] == 7)
				t->inverse = true;
			else if (t->params[r] == 27)
				t->inverse = false;
		}
		break;
	case 's':
		t->saved_x = t->x;
		t->saved_y = t->y;
		break;
	case 'u':
		t->x = t->saved_x;
		t->y = t->saved_y;
		break;
	default:
		break;		/* everything else is swallowed */
	}
}

/* Returns true when the byte was part of an escape sequence. */
static bool fj_text_escape(struct fj_text *t, unsigned char c)
{
	if (t->esc == 1) {
		t->esc = 0;
		if (c == '[') {
			t->esc = 2;
			t->nparams = 0;
			t->params[0] = 0;
			t->priv = false;
		} else if (c == 'c') {
			fj_text_clear(t);
			t->inverse = false;
		}
		return true;	/* ESC + one byte: either CSI opened or a swallowed sequence */
	}
	if (t->esc == 2) {
		if (c >= '0' && c <= '9') {
			if (t->nparams == 0)
				t->nparams = 1;
			if (t->nparams <= 4)
				t->params[t->nparams - 1] = t->params[t->nparams - 1] * 10 + (c - '0');
		} else if (c == ';') {
			if (t->nparams == 0)
				t->nparams = 1;
			if (t->nparams < 4)
				t->params[t->nparams++] = 0;
		} else if (c == '?') {
			t->priv = true;
		} else if (c >= 0x40 && c <= 0x7e) {
			t->esc = 0;
			fj_text_csi(t, c);
		} else if (c < 0x20) {
			t->esc = 0;	/* a control byte aborts the sequence and is handled as itself */
			return false;
		}
		return true;
	}
	if (c == 0x1b) {
		t->esc = 1;
		return true;
	}
	return false;
}

static void fj_text_newline(struct fj_text *t)
{
	unsigned int r;

	t->x = 0;
	if (++t->y < t->rows)
		return;
	t->y = t->rows - 1;
	t->cell_top = (t->cell_top + 1) % t->rows;
	if (t->remap) {
		t->top = t->cell_top * t->glyph_h;
		fj_text_fill_row(t, t->rows - 1, fj_text_word(t->nib, 0));
		if (t->hidden)
			fj_text_mark_dirty_all(t);
		else if (t->scroll)
			t->scroll(t->ctx, t->top);
		return;
	}
	/* A window has no register to move: the rows above the new bottom one are redrawn. */
	fj_text_fill_row(t, t->rows - 1, fj_text_word(t->nib, 0));
	if (t->hidden) {
		fj_text_mark_dirty_all(t);
		return;
	}
	for (r = 0; r + 1 < t->rows; r++)
		fj_text_repaint_row(t, r);
}

void fj_text_putc(struct fj_text *t, char c)
{
	unsigned char u = (unsigned char)c;

	if (fj_text_escape(t, u))
		return;
	switch (u) {
	case '\n':
		fj_text_newline(t);
		return;
	case '\r':
		t->x = 0;
		return;
	case '\b':
		if (t->x) {
			t->x--;
			fj_text_glyph(t, t->x, t->y, ' ');
		}
		return;
	case '\t':
		t->x = (t->x + 8u) & ~7u;
		if (t->x >= t->cols)
			fj_text_newline(t);
		return;
	default:
		if (u < 32)
			return;	/* other controls: nothing to draw */
	}
	fj_text_glyph(t, t->x, t->y, u);
	if (++t->x >= t->cols)
		fj_text_newline(t);
}

void fj_text_write(struct fj_text *t, const char *s, unsigned int n)
{
	while (n--)
		fj_text_putc(t, *s++);
}

bool fj_text_hide(struct fj_text *t)
{
	if (!t->cells)
		return false;
	t->hidden = true;
	t->dirty_all = false;
	t->has_dirty = false;
	t->dirty_y0 = t->dirty_y1 = 0;
	return true;
}

void fj_text_show(struct fj_text *t)
{
	t->hidden = false;
	t->dirty_all = false;
	t->has_dirty = false;
	t->dirty_y0 = t->dirty_y1 = 0;
}

void fj_text_repaint_ring_row(struct fj_text *t, unsigned int k)
{
	const u16 *row;
	unsigned int c;

	if (!t->cells || k >= t->rows)
		return;
	row = t->cells + k * t->cols;
	for (c = 0; c < t->cols; c++)
		fj_text_draw(t, k * t->glyph_h, c, (unsigned char)(row[c] & 0xffu), (row[c] & FJ_TEXT_CELL_INVERSE) != 0);
}

void fj_text_put_at(struct fj_text *t, unsigned int x, unsigned int y, unsigned char c, bool inverse)
{
	if (x >= t->cols || y >= t->rows)
		return;
	if (t->cells)
		t->cells[fj_text_ring_row(t, y) * t->cols + x] =
			(u16)(c | (inverse ? FJ_TEXT_CELL_INVERSE : 0u));
	if (!t->hidden)
		fj_text_draw(t, fj_text_line(t, y), x, c, inverse);
	else
		fj_text_mark_dirty(t, y);
}

void fj_text_repaint_row(struct fj_text *t, unsigned int r)
{
	const u16 *row;
	unsigned int line, c;

	if (!t->cells || r >= t->rows)
		return;
	fj_text_stat_row_repaints++;
	row = t->cells + fj_text_ring_row(t, r) * t->cols;
	line = fj_text_line(t, r);
	for (c = 0; c < t->cols; c++)
		fj_text_draw(t, line, c, (unsigned char)(row[c] & 0xffu), (row[c] & FJ_TEXT_CELL_INVERSE) != 0);
}

void fj_text_cursor(struct fj_text *t, bool on)
{
	u16 cell;

	if (!t->cells || t->hidden || t->x >= t->cols || t->y >= t->rows)
		return;
	cell = t->cells[fj_text_ring_row(t, t->y) * t->cols + t->x];
	fj_text_draw(t, fj_text_line(t, t->y), t->x, (unsigned char)(cell & 0xffu),
		     ((cell & FJ_TEXT_CELL_INVERSE) != 0) != on);
}

void fj_text_show_all(struct fj_text *t)
{
	unsigned int k;

	fj_text_show(t);
	fj_text_stat_batches++;
	for (k = 0; k < t->rows; k++)
		fj_text_repaint_row(t, k);	/* remapping: the same rows, in ring order */
	if (t->scroll)
		t->scroll(t->ctx, t->top);
}

void fj_text_flush_dirty(struct fj_text *t)
{
	unsigned int r;
	unsigned int y0, y1;

	if (t->dirty_all) {
		y0 = 0;
		y1 = t->rows;
	} else if (t->has_dirty) {
		y0 = t->dirty_y0;
		y1 = t->dirty_y1;
	} else {
		y0 = y1 = 0;
	}
	t->hidden = false;
	t->dirty_all = false;
	t->has_dirty = false;
	t->dirty_y0 = t->dirty_y1 = 0;
	fj_text_stat_batches++;
	for (r = y0; r < y1 && r < t->rows; r++)
		fj_text_repaint_row(t, r);
	if (t->scroll)
		t->scroll(t->ctx, t->top);
}
