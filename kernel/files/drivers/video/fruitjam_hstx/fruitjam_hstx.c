// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* Fruit Jam HSTX GREY4 scanout, pure C part. See fruitjam_hstx.h. */
#define pr_fmt(fmt) "fruitjam-hstx: " fmt

#include "fruitjam_hstx.h"

/* Both rasters run at 64.8 MHz. 720p RB: exactly 60.00 Hz. 1024x768 DMT: 59.82 Hz (-0.31 %). */
const struct fj_hstx_mode fj_hstx_720p_rb = { "1280x720 RB", 1280, 48, 32, 80, 720, 3, 5, 22 };
const struct fj_hstx_mode fj_hstx_1024x768 = { "1024x768", 1024, 24, 136, 160, 768, 3, 6, 29 };

unsigned int fj_hstx_refresh_millihz(const struct fj_hstx_mode *m)
{
	/* Line rate in millihertz without 64-bit arithmetic (noMMU has no __aeabi_uldivmod to spare). */
	unsigned int h = fj_hstx_h_total(m);
	unsigned int line_millihz = (FJ_HSTX_PIXEL_HZ / h) * 1000u + (FJ_HSTX_PIXEL_HZ % h) * 1000u / h;

	return line_millihz / fj_hstx_v_total(m);
}

unsigned int fj_hstx_hblank_ns(const struct fj_hstx_mode *m)
{
	unsigned int px = (unsigned int)m->h_front + m->h_sync + m->h_back;

	return px * 1000000u / (FJ_HSTX_PIXEL_HZ / 1000u);
}

bool fj_hstx_mode_ok(const struct fj_hstx_mode *m)
{
	unsigned int blank = (unsigned int)m->v_front + m->v_sync + m->v_back;

	if (m->h_active < FJ_HSTX_PX_PER_WORD || m->h_active % FJ_HSTX_PX_PER_WORD)
		return false;
	if (m->h_front < 16u || m->h_sync < 2u || m->h_back < 2u)	/* RAW_REPEAT counts; sink resync */
		return false;
	if (m->h_active > 4095u || (unsigned int)m->h_back + m->h_active > 4095u)
		return false;
	if (!m->v_active || !blank)
		return false;
	return FJ_HSTX_TABLE_WORDS(m) <= FJ_HSTX_TABLE_MAX;
}

void fj_hstx_build_lists(const struct fj_hstx_mode *m, struct fj_hstx_lists *l)
{
	u32 back_active = (u32)m->h_back + m->h_active;

	l->vblank_off[0] = FJ_HSTX_CMD_RAW_REPEAT | m->h_front; l->vblank_off[1] = FJ_HSTX_SYNC_V1_H1;
	l->vblank_off[2] = FJ_HSTX_CMD_RAW_REPEAT | m->h_sync;  l->vblank_off[3] = FJ_HSTX_SYNC_V1_H0;
	l->vblank_off[4] = FJ_HSTX_CMD_RAW_REPEAT | back_active; l->vblank_off[5] = FJ_HSTX_SYNC_V1_H1;

	l->vblank_on[0] = FJ_HSTX_CMD_RAW_REPEAT | m->h_front; l->vblank_on[1] = FJ_HSTX_SYNC_V0_H1;
	l->vblank_on[2] = FJ_HSTX_CMD_RAW_REPEAT | m->h_sync;  l->vblank_on[3] = FJ_HSTX_SYNC_V0_H0;
	l->vblank_on[4] = FJ_HSTX_CMD_RAW_REPEAT | back_active; l->vblank_on[5] = FJ_HSTX_SYNC_V0_H1;

	l->vactive[0] = FJ_HSTX_CMD_RAW_REPEAT | m->h_front; l->vactive[1] = FJ_HSTX_SYNC_V1_H1;
	l->vactive[2] = FJ_HSTX_CMD_NOP;
	l->vactive[3] = FJ_HSTX_CMD_RAW_REPEAT | m->h_sync;  l->vactive[4] = FJ_HSTX_SYNC_V1_H0;
	l->vactive[5] = FJ_HSTX_CMD_NOP;
	l->vactive[6] = FJ_HSTX_CMD_RAW_REPEAT | m->h_back;  l->vactive[7] = FJ_HSTX_SYNC_V1_H1;
	l->vactive[8] = FJ_HSTX_CMD_TMDS | m->h_active;
}

void fj_hstx_scroll_table(const struct fj_hstx_mode *m, u32 *table, u32 plane, unsigned int top)
{
	unsigned int pitch = fj_hstx_pitch(m), r;
	u32 *word = table + fj_hstx_row_source_index(m, 0);
	u32 src = plane + (top % m->v_active) * pitch, end = plane + m->v_active * pitch;

	for (r = 0; r < m->v_active; r++, word += 2u * FJ_HSTX_ENTRY_WORDS) {
		*word = src;
		src += pitch;
		if (src == end)
			src = plane;
	}
}

unsigned int fj_hstx_build_table(const struct fj_hstx_mode *m, const struct fj_hstx_table_env *e,
			     u32 *table, unsigned int max_words)
{
	unsigned int w = 0, line, wpl = fj_hstx_words_per_line(m), total = fj_hstx_v_total(m);
	unsigned int front = m->v_front, sync = front + m->v_sync, back = sync + m->v_back;

	if (!fj_hstx_mode_ok(m) || FJ_HSTX_TABLE_WORDS(m) > max_words)
		return 0;
	for (line = 0; line < total; line++) {
		if (line < back) {
			table[w++] = e->ctrl_line; table[w++] = e->fifo;
			table[w++] = FJ_HSTX_BLANK_WORDS;
			table[w++] = (line >= front && line < sync) ? e->vblank_on : e->vblank_off;
		} else {
			unsigned int row = line - back;

			table[w++] = e->ctrl_line; table[w++] = e->fifo;
			table[w++] = FJ_HSTX_ACTIVE_WORDS; table[w++] = e->vactive;
			table[w++] = line + 1 == total ? e->ctrl_last : e->ctrl_row; table[w++] = e->fifo;
			table[w++] = wpl; table[w++] = e->plane + row * e->pitch;
		}
	}
	return w;
}

void fj_hstx_fill(u8 *plane, const struct fj_hstx_mode *m, enum fj_hstx_pattern p, unsigned int arg)
{
	unsigned int pitch = fj_hstx_pitch(m), x, y;

	for (y = 0; y < m->v_active; y++) {
		for (x = 0; x < m->h_active; x++) {
			unsigned int level;

			switch (p) {
			case FJ_HSTX_PAT_RAMP:	/* 16 vertical bands, rotated by arg levels */
				level = (x * FJ_HSTX_LEVELS / m->h_active + arg) & 0x0fu;
				break;
			case FJ_HSTX_PAT_BARS:	/* 0, 5, 10, 15 every 64 px, black margin rows */
				level = (y < 16u || y + 16u > m->v_active) ? 0u : (x / 64u % 4u) * 5u;
				break;
			case FJ_HSTX_PAT_CHECKER:
				level = ((x / 8u + y / 8u) & 1u) ? 15u : 0u;
				break;
			case FJ_HSTX_PAT_FINE:	/* pixels alternate within every word: an expander that repeats pixel 0 shows black */
				level = (x & 1u) ? 15u : 0u;
				break;
			default:
				level = arg & 0x0fu;
			}
			fj_hstx_put(plane, pitch, x, y, level);
		}
	}
}
