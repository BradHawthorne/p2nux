// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* Host tests for the HSTX GREY4 scanout core (fruitjam_hstx.c). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fruitjam_hstx.h"

static unsigned failures, checks;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d: ", __func__, __LINE__); \
	printf(__VA_ARGS__); printf("\n"); } } while (0)

static void test_register_words(void)
{
	/* NBITS 3 / ROT 28 on every lane; ENC_N_SHIFTS 8, ENC_SHIFT 4, RAW_N_SHIFTS 1; CLKDIV 5, N_SHIFTS 5, SHIFT 2. */
	u32 tmds = (3u << 21) | (28u << 16) | (3u << 13) | (28u << 8) | (3u << 5) | 28u;
	u32 shift = (8u << 24) | (4u << 16) | (1u << 8);
	u32 csr = (5u << 28) | (5u << 16) | (2u << 8) | 2u | 1u;

	CHECK(FJ_HSTX_EXPAND_TMDS == tmds, "expand_tmds %08x", tmds);
	CHECK(FJ_HSTX_EXPAND_SHIFT == shift, "expand_shift %08x", shift);
	CHECK(FJ_HSTX_CSR == csr, "csr %08x", csr);
	CHECK(FJ_HSTX_SYNC_V1_H1 == (0x2abu | (0x354u << 10) | (0x354u << 20)), "idle sync word");
	CHECK(FJ_HSTX_SYNC_V0_H0 == (0x354u | (0x354u << 10) | (0x354u << 20)), "both asserted");
}

static void test_modes(void)
{
	CHECK(fj_hstx_mode_ok(&fj_hstx_720p_rb) && fj_hstx_mode_ok(&fj_hstx_1024x768), "both modes sound");
	CHECK(fj_hstx_h_total(&fj_hstx_720p_rb) == 1440 && fj_hstx_v_total(&fj_hstx_720p_rb) == 750, "720p raster 1440x750");
	CHECK(fj_hstx_h_total(&fj_hstx_1024x768) == 1344 && fj_hstx_v_total(&fj_hstx_1024x768) == 806, "1024x768 raster 1344x806");
	CHECK(fj_hstx_refresh_millihz(&fj_hstx_720p_rb) == 60000, "720p 60.000 Hz, got %u", fj_hstx_refresh_millihz(&fj_hstx_720p_rb));
	CHECK(fj_hstx_refresh_millihz(&fj_hstx_1024x768) == 59819, "1024x768 59.819 Hz, got %u", fj_hstx_refresh_millihz(&fj_hstx_1024x768));
	CHECK(fj_hstx_hblank_ns(&fj_hstx_720p_rb) == 2469 && fj_hstx_hblank_ns(&fj_hstx_1024x768) == 4938,
	      "hblank 2469 / 4938 ns, got %u / %u", fj_hstx_hblank_ns(&fj_hstx_720p_rb), fj_hstx_hblank_ns(&fj_hstx_1024x768));
	CHECK(fj_hstx_pitch(&fj_hstx_720p_rb) == 640 && fj_hstx_words_per_line(&fj_hstx_720p_rb) == 160, "720p pitch/words");
	CHECK(fj_hstx_plane_bytes(&fj_hstx_720p_rb) == 460800 && fj_hstx_plane_bytes(&fj_hstx_1024x768) == 393216, "plane sizes");
	CHECK(FJ_HSTX_TABLE_WORDS(&fj_hstx_720p_rb) == 5880 && FJ_HSTX_TABLE_WORDS(&fj_hstx_1024x768) == 6296, "table words");

	struct fj_hstx_mode bad = fj_hstx_720p_rb;
	bad.h_front = 8;
	CHECK(!fj_hstx_mode_ok(&bad), "h_front below 16 refused");
	bad = fj_hstx_720p_rb; bad.h_active = 1284;
	CHECK(!fj_hstx_mode_ok(&bad), "h_active not a multiple of 8 refused");
	bad = fj_hstx_720p_rb; bad.v_active = 900;
	CHECK(!fj_hstx_mode_ok(&bad), "table over %u words refused", FJ_HSTX_TABLE_MAX);
}

static void test_lists(void)
{
	struct fj_hstx_lists l;

	fj_hstx_build_lists(&fj_hstx_720p_rb, &l);
	CHECK(l.vblank_off[0] == (FJ_HSTX_CMD_RAW_REPEAT | 48) && l.vblank_off[1] == FJ_HSTX_SYNC_V1_H1, "front porch idle");
	CHECK(l.vblank_off[2] == (FJ_HSTX_CMD_RAW_REPEAT | 32) && l.vblank_off[3] == FJ_HSTX_SYNC_V1_H0, "hsync asserted");
	CHECK(l.vblank_off[4] == (FJ_HSTX_CMD_RAW_REPEAT | 1360) && l.vblank_off[5] == FJ_HSTX_SYNC_V1_H1, "back porch + active idle");
	CHECK(l.vblank_on[1] == FJ_HSTX_SYNC_V0_H1 && l.vblank_on[3] == FJ_HSTX_SYNC_V0_H0 && l.vblank_on[5] == FJ_HSTX_SYNC_V0_H1, "vsync asserted");
	CHECK(l.vactive[2] == FJ_HSTX_CMD_NOP && l.vactive[5] == FJ_HSTX_CMD_NOP, "the two load-bearing NOPs");
	CHECK(l.vactive[6] == (FJ_HSTX_CMD_RAW_REPEAT | 80) && l.vactive[8] == (FJ_HSTX_CMD_TMDS | 1280), "back porch then TMDS active");
}

static void test_table(void)
{
	static u32 table[FJ_HSTX_TABLE_MAX];
	const struct fj_hstx_mode *m = &fj_hstx_720p_rb;
	struct fj_hstx_table_env e = { .plane = 0x20000000u, .pitch = 640, .vblank_off = 0x1000, .vblank_on = 0x2000,
				       .vactive = 0x3000, .fifo = 0x50600004u, .ctrl_line = 0xaa, .ctrl_row = 0xcc,
				       .ctrl_last = 0xbb };
	unsigned n = fj_hstx_build_table(m, &e, table, FJ_HSTX_TABLE_MAX), i, bad = 0;

	CHECK(n == 5880, "720p table has 5880 words, got %u", n);
	CHECK(table[0] == 0xaa && table[1] == 0x50600004u && table[2] == 6 && table[3] == 0x1000, "line 0: blank, vsync off");
	CHECK(table[3 * 4 + 2] == 6 && table[3 * 4 + 3] == 0x2000, "line 3: vsync on");
	CHECK(table[8 * 4 + 3] == 0x1000, "line 8: back porch, vsync off");
	CHECK(table[120] == 0xaa && table[122] == 9 && table[123] == 0x3000 && table[124] == 0xcc &&
	      table[126] == 160 && table[127] == 0x20000000u, "row 0 after 30 blank lines");
	CHECK(table[134] == 160 && table[135] == 0x20000000u + 640, "row 1 at plane + pitch");
	CHECK(fj_hstx_row_source_index(m, 0) == 127 && fj_hstx_row_source_index(m, 1) == 135 &&
	      table[fj_hstx_row_source_index(m, 719)] == 0x20000000u + 719u * 640u, "row source index");
	CHECK(table[n - 4] == 0xbb && table[n - 2] == 160 && table[n - 1] == 0x20000000u + 719u * 640u,
	      "last row chains to the restart channel");
	for (i = 0; i < n; i += 4)
		bad += table[i + 2] == 0 || table[i + 1] != 0x50600004u ||
		       table[i] != (i == n - 4 ? 0xbbu : table[i + 3] >= 0x20000000u ? 0xccu : 0xaau);
	CHECK(bad == 0, "every entry non-empty, into the FIFO, list/row/last control (%u bad)", bad);
	CHECK(fj_hstx_build_table(m, &e, table, 100) == 0, "too small a table refused");
	n = fj_hstx_build_table(&fj_hstx_1024x768, &e, table, FJ_HSTX_TABLE_MAX);
	CHECK(n == 6296 && table[n - 2] == 128, "1024x768 table 6296 words, 128 words per row");
}

/* K7 lap 6: the scroll's walk writes what the per-row formula did, and only the row sources. */
static void test_scroll(void)
{
	static u32 table[FJ_HSTX_TABLE_MAX], before[FJ_HSTX_TABLE_MAX];
	const struct fj_hstx_mode *modes[] = { &fj_hstx_720p_rb, &fj_hstx_1024x768 };
	struct fj_hstx_table_env e = { .plane = 0x20000000u, .pitch = 640, .vblank_off = 0x1000, .vblank_on = 0x2000,
				       .vactive = 0x3000, .fifo = 0x50600004u, .ctrl_line = 0xaa, .ctrl_row = 0xcc,
				       .ctrl_last = 0xbb };
	unsigned int k, t, r, i, bad = 0, others = 0;

	for (k = 0; k < 2; k++) {
		const struct fj_hstx_mode *m = modes[k];
		unsigned int v = m->v_active, tops[] = { 0, 1, 2, v - 1, v, v + 17, 3 * v + 5, 12345 };
		unsigned int n;

		e.pitch = fj_hstx_pitch(m);
		n = fj_hstx_build_table(m, &e, table, FJ_HSTX_TABLE_MAX);
		for (t = 0; t < sizeof(tops) / sizeof(tops[0]); t++) {
			memcpy(before, table, sizeof(table));
			fj_hstx_scroll_table(m, table, 0x20000000u, tops[t]);
			for (r = 0; r < v; r++)
				bad += table[fj_hstx_row_source_index(m, r)] !=
				       0x20000000u + ((r + tops[t]) % v) * fj_hstx_pitch(m);
			for (i = 0; i < n; i++) {
				bool source = i >= fj_hstx_row_source_index(m, 0) &&
					      (i - fj_hstx_row_source_index(m, 0)) % (2u * FJ_HSTX_ENTRY_WORDS) == 0 &&
					      (i - fj_hstx_row_source_index(m, 0)) / (2u * FJ_HSTX_ENTRY_WORDS) < v;

				others += !source && table[i] != before[i];
			}
		}
	}
	CHECK(bad == 0, "the walk writes every row's source as the formula did (%u wrong)", bad);
	CHECK(others == 0, "and nothing else (%u other words changed)", others);
}

static void test_patterns(void)
{
	static u8 plane[460800];
	const struct fj_hstx_mode *m = &fj_hstx_720p_rb;

	fj_hstx_fill(plane, m, FJ_HSTX_PAT_LEVEL, 15);
	CHECK(plane[0] == 0xff && plane[460799] == 0xff, "solid white fills every nibble");
	fj_hstx_fill(plane, m, FJ_HSTX_PAT_RAMP, 0);
	CHECK((plane[0] & 0x0f) == 0 && (plane[0] >> 4) == 0, "ramp starts at level 0");
	CHECK((plane[39] & 0x0f) == 0 && (plane[40] & 0x0f) == 1, "band 1 starts at x = 80 (byte 40): 16 bands of 80 px");
	CHECK((plane[639] >> 4) == 15, "ramp ends at level 15");
	fj_hstx_fill(plane, m, FJ_HSTX_PAT_RAMP, 8);
	CHECK((plane[0] & 0x0f) == 8 && (plane[639] >> 4) == 7, "rotated ramp wraps");
	fj_hstx_put(plane, 640, 3, 0, 9);
	CHECK((plane[1] >> 4) == 9 && (plane[1] & 0x0f) == 8, "odd x is the high nibble");
	fj_hstx_fill(plane, m, FJ_HSTX_PAT_CHECKER, 0);
	CHECK(plane[0] == 0x00 && plane[4] == 0xff && plane[640 * 8] == 0xff, "8x8 checker");
}

int main(void)
{
	test_register_words();
	test_modes();
	test_lists();
	test_table();
	test_scroll();
	test_patterns();
	{
		static u8 plane[640 * 720];
		u32 w;

		fj_hstx_fill(plane, &fj_hstx_720p_rb, FJ_HSTX_PAT_FINE, 0);
		memcpy(&w, plane, 4);
		CHECK(w == 0xf0f0f0f0u, "fine pattern: pixel 0 black, pixel 1 white, per word %08x", w);
	}
	printf("test_hstx: %u checks, %u failures\n", checks, failures);
	return failures ? 1 : 0;
}
