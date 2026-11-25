// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* Host tests for the text layer (fruitjam_hstx_text.c): rendering, cursor, wrap, ring scroll, cells hidden and repainted. */
#include <stdio.h>
#include <string.h>
#include "fruitjam_hstx_text.h"

static int fails, checks;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* A 64x32 plane (8 cols x 2 rows of 8x16 glyphs); pitch 32 B. */
enum { W = 64, H = 32, PITCH = W / 2, GH = 16 };
static u8 plane[H * PITCH];
static u8 font[256 * GH];
static unsigned scrolls, last_top;

static void on_scroll(void *ctx, unsigned top)
{
	scrolls++;
	last_top = top;
	CHECK(ctx == (void *)0x1234, "scroll ctx");
}

static u32 word_at(unsigned line, unsigned col)
{
	u32 w;

	memcpy(&w, plane + line * PITCH + col * 4, 4);
	return w;
}

/*
 * The cell model: text written while hidden, then shown again, must leave the plane byte-identical
 * to the same text written visibly, whatever the owner drew meanwhile, across scrolls, erases and
 * inverse video; and a row-by-row repaint interrupted by more output must end the same way.
 */
enum { CW = 64, CH = 48, CPITCH = CW / 2 };	/* 8 x 3 cells */
static u8 plane_a[CH * CPITCH], plane_b[CH * CPITCH];
static u16 cells_a[3 * 8], cells_b[3 * 8];
static unsigned scroll_a, top_a;

static void on_scroll_a(void *ctx, unsigned top)
{
	(void)ctx;
	scroll_a++;
	top_a = top;
}

static void test_cells(void)
{
	static const char before[] = "AB\x1b[7mC\x1b[0m\n";
	static const char during[] = "BBBBBBBB" "CA\x1b[7mAB\x1b[0m\n" "A\x1b[2DB\x1b[K\nAC\x1b[1;2HC";
	static const char after[] = "\n\nAB";
	struct fj_text a, b, none = { .cells = NULL };
	unsigned k, scrolls_before;

	memset(plane_a, 0x33, sizeof(plane_a));
	memset(plane_b, 0x77, sizeof(plane_b));
	fj_text_init(&a, plane_a, CPITCH, CW, CH, font, GH, 15, 1, cells_a, on_scroll_a, NULL);
	fj_text_init(&b, plane_b, CPITCH, CW, CH, font, GH, 15, 1, cells_b, NULL, NULL);
	fj_text_clear(&a);
	fj_text_clear(&b);
	CHECK(cells_a[0] == ' ' && !fj_text_hide(&none), "cells start blank; no cells, no hiding");

	fj_text_write(&a, before, sizeof(before) - 1);
	fj_text_write(&b, before, sizeof(before) - 1);
	CHECK(cells_a[2] == ('C' | FJ_TEXT_CELL_INVERSE) && cells_a[0] == 'A', "a cell keeps its char and the inverse bit");

	CHECK(fj_text_hide(&a), "hide");
	memset(plane_a, 0xa5, sizeof(plane_a));	/* the owner draws */
	scrolls_before = scroll_a;
	fj_text_write(&a, during, sizeof(during) - 1);
	fj_text_write(&b, during, sizeof(during) - 1);
	for (k = 0; k < sizeof(plane_a) && plane_a[k] == 0xa5; k++)
		;
	CHECK(k == sizeof(plane_a), "hidden writes leave the owner's plane alone (first change at %u)", k);
	CHECK(scroll_a == scrolls_before && a.top == b.top && a.top != 0, "hidden scrolls move top (%u) without calling the scanout", a.top);

	fj_text_show_all(&a);
	CHECK(!memcmp(plane_a, plane_b, sizeof(plane_a)), "shown again: the plane equals text written visibly");
	CHECK(scroll_a == scrolls_before + 1 && top_a == a.top, "show points the scanout at top once");

	/* Row by row, with output arriving between the rows. */
	CHECK(fj_text_hide(&a), "hide again");
	memset(plane_a, 0x5a, sizeof(plane_a));
	fj_text_show(&a);
	fj_text_repaint_ring_row(&a, 0);
	fj_text_write(&a, after, sizeof(after) - 1);
	fj_text_write(&b, after, sizeof(after) - 1);
	for (k = 1; k < a.rows; k++)
		fj_text_repaint_ring_row(&a, k);
	CHECK(!memcmp(plane_a, plane_b, sizeof(plane_a)), "a repaint interrupted by scrolling output ends identical");
	CHECK(a.top == b.top, "and at the same top");

	/* The cursor: the cell under it drawn inverted, then as stored; the cells never change. */
	fj_text_write(&a, "\x1b[2J\x1b[1;1HA", 11);
	{
		u16 before = cells_a[a.cell_top * a.cols + 1];
		unsigned line = fj_text_line(&a, 0);
		u32 w;

		fj_text_cursor(&a, true);
		memcpy(&w, plane_a + line * CPITCH + 1 * 4, 4);
		CHECK(w == fj_text_word(a.nib_inv, 0), "cursor on a blank cell: foreground fill");
		CHECK(cells_a[a.cell_top * a.cols + 1] == before, "cursor leaves the cells alone");
		fj_text_cursor(&a, false);
		memcpy(&w, plane_a + line * CPITCH + 1 * 4, 4);
		CHECK(w == fj_text_word(a.nib, 0), "cursor off: background again");
		fj_text_write(&a, "\x1b[1;1H", 6);
		fj_text_cursor(&a, true);
		memcpy(&w, plane_a + line * CPITCH, 4);
		CHECK(w == fj_text_word(a.nib_inv, 0xff), "cursor on the full glyph A: inverted");
		fj_text_cursor(&a, false);
		memcpy(&w, plane_a + line * CPITCH, 4);
		CHECK(w == fj_text_word(a.nib, 0xff), "and back");
	}
}

/*
 * A window (fj_text_init_window): the same cells and the same glyphs, but it draws inside its own
 * rectangle only, and because the scanout's one `top` register belongs to whoever remaps, it
 * scrolls by redrawing. What matters is that nothing outside the rectangle is ever written, that a
 * scroll leaves the window showing what the cells say, and that a repaint from the cells is exact.
 */
enum { WW = 64, WH = 64, WPITCH = WW / 2, WX = 16, WY = 16, WCW = 32, WCH = 32 };
static u8 plane_w[WH * WPITCH], plane_snapshot[WH * WPITCH];
static u16 cells_w[(WCH / GH) * (WCW / 8)], cells_w2[(WCH / GH) * (WCW / 8)];

static u32 wword(unsigned line, unsigned col)
{
	u32 w;

	memcpy(&w, plane_w + line * WPITCH + col * 4, 4);
	return w;
}

/* Bytes outside the window rectangle that are no longer the sentinel. */
static unsigned outside_changed(void)
{
	unsigned line, byte, changed = 0;

	for (line = 0; line < WH; line++)
		for (byte = 0; byte < WPITCH; byte++) {
			bool inside = line >= WY && line < WY + WCH &&
				      byte >= WX / 2 && byte < (WX + WCW) / 2;

			if (!inside && plane_w[line * WPITCH + byte] != 0xa5)
				changed++;
		}
	return changed;
}


/*
 * A3 thin batching: hide → many scrolling newlines → show_all must draw far fewer
 * plane glyphs than the same sequence written live (every scroll repaints rows).
 */
static void test_batch_draws(void)
{
	struct fj_text live, batched;
	static u16 cells_live[(WCH / GH) * (WCW / 8)], cells_batched[(WCH / GH) * (WCW / 8)];
	static u8 plane_live[WH * WPITCH], plane_batched[WH * WPITCH];
	char burst[96];
	unsigned i, n = 0;
	unsigned long live_draws, live_rows, live_batches;
	unsigned long batch_draws, batch_rows, batch_batches;

	/* Enough newlines to scroll a 2-row window many times. */
	for (i = 0; i < 40 && n + 3u < sizeof(burst); i++) {
		burst[n++] = 'A';
		burst[n++] = 'B';
		burst[n++] = '\n';
	}

	memset(plane_live, 0, sizeof(plane_live));
	memset(plane_batched, 0, sizeof(plane_batched));
	CHECK(fj_text_init_window(&live, plane_live, WPITCH, WX, WY, WCW, WCH, font, GH, 15, 0, cells_live),
	      "live window");
	CHECK(fj_text_init_window(&batched, plane_batched, WPITCH, WX, WY, WCW, WCH, font, GH, 15, 0, cells_batched),
	      "batched window");
	fj_text_clear(&live);
	fj_text_clear(&batched);

	fj_text_stats_reset();
	fj_text_write(&live, burst, n);
	fj_text_stats_get(&live_draws, &live_rows, &live_batches);

	fj_text_stats_reset();
	CHECK(fj_text_hide(&batched), "hide for batch");
	fj_text_write(&batched, burst, n);
	fj_text_flush_dirty(&batched);
	fj_text_stats_get(&batch_draws, &batch_rows, &batch_batches);

	CHECK(batch_batches == 1, "show_all counts one batch (got %lu)", batch_batches);
	CHECK(batch_draws < live_draws / 4u,
	      "batched draws (%lu) far fewer than live (%lu); row_repaints live=%lu batch=%lu",
	      batch_draws, live_draws, live_rows, batch_rows);
	CHECK(!memcmp(plane_live + WY * WPITCH + WX / 2, plane_batched + WY * WPITCH + WX / 2, WCW / 2),
	      "batched flush leaves the same window pixels as live mode");
}

static void test_window(void)
{
	struct fj_text w, w2;
	unsigned i;

	CHECK(!fj_text_init_window(&w, plane_w, WPITCH, 4, WY, WCW, WCH, font, GH, 15, 0, cells_w),
	      "a window must start on a cell boundary");
	CHECK(!fj_text_init_window(&w, plane_w, WPITCH, WX, WY, 12, WCH, font, GH, 15, 0, cells_w),
	      "a window must be whole cells wide");
	CHECK(!fj_text_init_window(&w, plane_w, WPITCH, WX, WY, WCW, WCH + 1, font, GH, 15, 0, cells_w),
	      "a window must be whole glyph rows tall");

	memset(plane_w, 0xa5, sizeof(plane_w));
	CHECK(fj_text_init_window(&w, plane_w, WPITCH, WX, WY, WCW, WCH, font, GH, 15, 0, cells_w),
	      "a window of whole cells");
	CHECK(w.cols == 4 && w.rows == 2 && !w.remap && !w.scroll, "4x2 cells, no remapping, no scanout callback");
	fj_text_clear(&w);
	CHECK(!outside_changed(), "clearing a window writes nothing outside it (%u bytes)", outside_changed());
	CHECK(wword(WY, WX / 8) == 0 && wword(WY + WCH - 1, (WX + WCW) / 8 - 1) == 0, "the window itself is blank");

	fj_text_write(&w, "AB\nCA", 5);
	CHECK(!outside_changed(), "writing stays inside the window");
	CHECK(wword(WY, WX / 8) == 0xffffffffu && wword(WY, WX / 8 + 1) == 0x0000000fu,
	      "row 0 (AB) drawn at the window's first line");
	CHECK(wword(WY + GH, WX / 8) == 0xf0000000u && wword(WY + GH, WX / 8 + 1) == 0xffffffffu,
	      "row 1 (CA) drawn a glyph lower, still inside the window");

	/* The third line scrolls: with no register to move, the window redraws from the cells. */
	fj_text_write(&w, "\nBA", 3);
	CHECK(w.top == 0 && w.cell_top == 1, "a window scrolls its cell ring, never the scanout (top %u)", w.top);
	CHECK(!outside_changed(), "a scroll writes nothing outside the window");
	CHECK(wword(WY, WX / 8) == 0xf0000000u && wword(WY, WX / 8 + 1) == 0xffffffffu,
	      "after the scroll the first row shows what was the second (CA)");
	CHECK(wword(WY + GH, WX / 8) == 0x0000000fu && wword(WY + GH, WX / 8 + 1) == 0xffffffffu,
	      "and the new bottom row shows BA");

	memcpy(plane_snapshot, plane_w, sizeof(plane_w));
	fj_text_show_all(&w);
	CHECK(!memcmp(plane_snapshot, plane_w, sizeof(plane_w)), "a repaint from the cells reproduces the window exactly");

	memset(plane_w, 0xa5, sizeof(plane_w));	/* damage: the whole plane, as an owner or a menu would */
	fj_text_show_all(&w);
	for (i = 0; i < WH * WPITCH; i++) {
		unsigned line = i / WPITCH, byte = i % WPITCH;
		bool inside = line >= WY && line < WY + WCH && byte >= WX / 2 && byte < (WX + WCW) / 2;

		if (!inside && plane_w[i] != 0xa5)
			break;
	}
	CHECK(i == WH * WPITCH, "repairing a window repairs only the window (byte %u)", i);
	CHECK(!memcmp(plane_snapshot + WY * WPITCH + WX / 2, plane_w + WY * WPITCH + WX / 2, WCW / 2),
	      "and the repaired pixels equal what was there before the damage");

	/* A second window beside the first: neither writes into the other. */
	CHECK(fj_text_init_window(&w2, plane_w, WPITCH, WX + WCW, WY, WCW - 8, WCH, font, GH, 15, 0, cells_w2),
	      "a second window beside the first");
	fj_text_clear(&w2);
	fj_text_write(&w2, "AAA\nAAA\nAAA", 11);
	CHECK(!memcmp(plane_snapshot + WY * WPITCH + WX / 2, plane_w + WY * WPITCH + WX / 2, WCW / 2),
	      "the first window's pixels are untouched by the second");

	/*
	 * Chrome is placed, not typed: the last cell of a row must not wrap, scroll or clear the row,
	 * which is what a status bar or a heading needs and what typing it would do. A one-row window
	 * below the others, so this touches nothing already checked.
	 */
	{
		struct fj_text one;
		static u16 cells_one[4];
		u8 keep[WPITCH];
		unsigned before_top, last = WCW / 8u - 1u;

		CHECK(fj_text_init_window(&one, plane_w, WPITCH, WX, WY + WCH, WCW, GH, font, GH, 15, 0, cells_one),
		      "a window one row tall");
		fj_text_clear(&one);
		before_top = one.cell_top;
		fj_text_put_at(&one, last, 0, 'A', false);
		CHECK(one.cell_top == before_top && one.x == 0 && one.y == 0,
		      "placing the last cell of the only row moves nothing");
		CHECK(wword(WY + WCH, WX / 8u + last) == 0xffffffffu, "and it is drawn where it was placed");
		CHECK((cells_one[last] & 0xffu) == 'A', "and stored in that cell");
		fj_text_put_at(&one, 0, 0, 'B', true);
		CHECK(cells_one[0] == ('B' | FJ_TEXT_CELL_INVERSE), "the inverse bit is stored with the char");
		CHECK(wword(WY + WCH, WX / 8u) == 0xfffffff0u, "inverse video: the glyph's own pixel is background");
		memcpy(keep, plane_w + (WY + WCH) * WPITCH, WPITCH);
		fj_text_put_at(&one, one.cols, 0, 'A', false);
		fj_text_put_at(&one, 0, 1, 'A', false);
		CHECK(!memcmp(keep, plane_w + (WY + WCH) * WPITCH, WPITCH),
		      "a cell outside the window is ignored, not drawn somewhere else");
	}
}

int main(void)
{
	struct fj_text t;
	unsigned i;

	/* Glyphs: 'A' all pixels, 'B' the left pixel only, 'C' the right pixel only. */
	memset(font, 0, sizeof(font));
	memset(font + 'A' * GH, 0xff, GH);
	memset(font + 'B' * GH, 0x80, GH);
	memset(font + 'C' * GH, 0x01, GH);
	memset(plane, 0x55, sizeof(plane));

	fj_text_init(&t, plane, PITCH, W, H, font, GH, 15, 0, NULL, on_scroll, (void *)0x1234);
	CHECK(t.cols == 8 && t.rows == 2, "8x2 cells, got %ux%u", t.cols, t.rows);
	CHECK(fj_text_word(t.nib, 0xff) == 0xffffffffu && fj_text_word(t.nib, 0x80) == 0x0000000fu && fj_text_word(t.nib, 0x01) == 0xf0000000u,
	      "expander: left pixel in the low nibble");
	{	/* K7 lap 6: the nibble tables give every byte the 8-pixel expansion they replaced, both senses */
		struct fj_text u;
		unsigned int b, i, bad = 0;

		fj_text_init(&u, plane, PITCH, W, H, font, GH, 9, 6, NULL, on_scroll, NULL);
		for (b = 0; b < 256; b++) {
			uint32_t want = 0, inv = 0;

			for (i = 0; i < 8; i++) {
				want |= (uint32_t)(((b >> (7 - i)) & 1u) ? 9u : 6u) << (4 * i);
				inv |= (uint32_t)(((b >> (7 - i)) & 1u) ? 6u : 9u) << (4 * i);
			}
			bad += fj_text_word(u.nib, b) != want || fj_text_word(u.nib_inv, b) != inv;
		}
		CHECK(bad == 0, "every byte expands as the 256-word tables did (%u differ)", bad);
	}
	fj_text_clear(&t);
	CHECK(word_at(0, 0) == 0 && word_at(31, 7) == 0, "clear blanks the whole plane");

	fj_text_write(&t, "AB", 2);
	CHECK(t.x == 2 && t.y == 0, "cursor after two glyphs");
	for (i = 0; i < GH; i++)
		CHECK(word_at(i, 0) == 0xffffffffu && word_at(i, 1) == 0x0000000fu, "glyph rows at line %u", i);
	CHECK(word_at(GH, 0) == 0, "row 1 untouched");

	fj_text_write(&t, "\rC", 2);
	CHECK(word_at(0, 0) == 0xf0000000u && t.x == 1, "carriage return overwrites column 0");
	fj_text_write(&t, "\b", 1);
	CHECK(t.x == 0 && word_at(0, 0) == 0, "backspace erases the cell");
	fj_text_write(&t, "\t", 1);
	CHECK(t.x == 0 && t.y == 1, "tab past the last column wraps to the next row");

	fj_text_write(&t, "AAAAAAAA", 8);	/* fills row 1: wraps, which scrolls */
	CHECK(scrolls == 1 && last_top == GH, "wrap at the last row scrolls by one glyph height, got %u scrolls top %u", scrolls, last_top);
	CHECK(t.x == 0 && t.y == 1, "cursor on the (new) last row");
	CHECK(fj_text_line(&t, 0) == GH && fj_text_line(&t, 1) == 0, "ring: row 0 is plane line 16, row 1 wraps to line 0");
	CHECK(word_at(GH, 0) == 0xffffffffu, "the A row is now text row 0");
	for (i = 0; i < GH; i++)
		CHECK(word_at(i, 0) == 0 && word_at(i, 7) == 0, "the new bottom row is blank at line %u", i);

	fj_text_write(&t, "B\n", 2);
	CHECK(scrolls == 2 && last_top == 0 && word_at(0, 0) == 0x0000000fu, "newline on the last row scrolls; ring wraps top to 0");
	CHECK(fj_text_line(&t, 1) == GH, "row 1 back at line 16 after the wrap");
	CHECK(word_at(GH, 0) == 0, "bottom row cleared after the second scroll");

	fj_text_write(&t, "\x01", 1);
	CHECK(t.x == 0, "other control bytes draw nothing");

	/* VT100 subset. */
	fj_text_clear(&t);
	fj_text_write(&t, "AAAA\x1b[2J", 8);
	CHECK(t.x == 0 && t.y == 0 && word_at(0, 0) == 0 && word_at(0, 3) == 0, "CSI 2J clears and homes");
	fj_text_write(&t, "AAAA\x1b[2D\x1b[K", 11);
	CHECK(t.x == 2 && word_at(0, 1) == 0xffffffffu && word_at(0, 2) == 0 && word_at(0, 3) == 0, "CSI D moves left, CSI K erases to the end");
	fj_text_write(&t, "\x1b[2;3HB", 7);
	CHECK(t.x == 3 && t.y == 1 && word_at(GH, 2) == 0x0000000fu, "CSI r;c H positions 1-based, then draws");
	fj_text_write(&t, "\x1b[7mA\x1b[0mA", 10);
	CHECK(word_at(GH, 3) == 0 && word_at(GH + 1, 3) == 0, "inverse: the full glyph A shows the background level");
	CHECK(word_at(GH, 4) == 0xffffffffu, "back to normal after CSI 0m");
	fj_text_write(&t, "\x1b[?25l\x1b[1;1H", 12);
	CHECK(t.x == 0 && t.y == 0 && word_at(GH, 4) == 0xffffffffu, "private modes are swallowed; home again");
	fj_text_write(&t, "\x1b" "c", 2);
	CHECK(word_at(GH, 4) == 0 && t.x == 0 && t.y == 0, "ESC c resets");
	fj_text_write(&t, "\x1b[3;1H\x1b[s\x1b[1;1H\x1b[u", 18);
	CHECK(t.x == 0 && t.y == 1, "save/restore cursor (row 3 clamps to the last row, 1)");

	test_cells();
	test_window();
	test_batch_draws();
	printf("test_text: %d checks, %d failures\n", checks, fails);
	return fails ? 1 : 0;
}
