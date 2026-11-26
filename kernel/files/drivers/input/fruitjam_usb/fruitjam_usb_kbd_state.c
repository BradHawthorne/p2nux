// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* A boot keyboard's snapshot, trust and typematic (fruitjam_usb_kbd_state.h). */
#ifdef __KERNEL__
#define pr_fmt(fmt) "fruitjam-usb: " fmt

#include <linux/module.h>
#include <linux/string.h>
#else
#include <string.h>
#endif
#include "fruitjam_usb_kbd_state.h"

void fj_kbd_reset(struct fj_kbd_state *k)
{
	memset(k->snap, 0, sizeof(k->snap));
	k->trusted = true;
	k->repeat_key = 0;
	k->repeat_at = 0;
	k->delay_ns = FJ_KBD_REPEAT_DELAY_NS;
	k->period_ns = FJ_KBD_REPEAT_RATE_NS;
}

static bool held(const u8 report[8], u8 usage)
{
	unsigned int i;

	for (i = 2; i < 8; i++)
		if (report[i] == usage)
			return true;
	return false;
}

unsigned int fj_kbd_report(struct fj_kbd_state *k, const u8 report[8], s64 now, u8 presses[6])
{
	unsigned int i, n = 0;

	if (report[2] == FJ_KBD_ROLLOVER) {	/* too many keys: which are held is unknown */
		k->rollovers++;
		return 0;
	}
	for (i = 2; i < 8; i++) {
		u8 u = report[i];

		if (u > FJ_KBD_ROLLOVER && !held(k->snap, u))
			presses[n++] = u;
	}
	for (i = 2; i < 8; i++)
		if (k->snap[i] > FJ_KBD_ROLLOVER && !held(report, k->snap[i]))
			k->releases++;
	k->presses += n;
	if (n && k->period_ns > 0) {
		/* The array is a set, not an order: the last new usage in it stands for "most recent". */
		k->repeat_key = presses[n - 1];
		k->repeat_at = now + k->delay_ns;
	} else if (k->repeat_key && !held(report, k->repeat_key)) {
		k->repeat_key = 0;
	}
	memcpy(k->snap, report, sizeof(k->snap));
	k->trusted = true;
	return n;
}

unsigned int fj_kbd_transitions(const u8 from[8], const u8 to[8], struct fj_kbd_change out[FJ_KBD_CHANGES_MAX])
{
	unsigned int i, n = 0;

	for (i = 2; i < 8; i++)
		if (from[i] > FJ_KBD_ROLLOVER && !held(to, from[i]))
			out[n++] = (struct fj_kbd_change){ .pressed = 0, .usage = from[i] };
	for (i = 0; i < 8; i++) {
		u8 bit = (u8)(1u << i);

		if ((from[0] ^ to[0]) & bit)
			out[n++] = (struct fj_kbd_change){ .pressed = (to[0] & bit) != 0, .usage = (u8)(FJ_KBD_MODIFIER_USAGE + i) };
	}
	for (i = 2; i < 8; i++)
		if (to[i] > FJ_KBD_ROLLOVER && !held(from, to[i]))
			out[n++] = (struct fj_kbd_change){ .pressed = 1, .usage = to[i] };
	return n;
}

unsigned int fj_kbd_held(const u8 report[8], u8 usages[FJ_KBD_HELD_MAX])
{
	unsigned int i, n = 0;

	for (i = 0; i < 8; i++)
		if (report[0] & (1u << i))
			usages[n++] = (u8)(FJ_KBD_MODIFIER_USAGE + i);
	for (i = 2; i < 8; i++)
		if (report[i] > FJ_KBD_ROLLOVER)
			usages[n++] = report[i];
	return n;
}

void fj_kbd_corrupt(struct fj_kbd_state *k)
{
	k->trusted = false;
	k->repeat_key = 0;
	k->untrusted++;
}

u8 fj_kbd_repeat_due(struct fj_kbd_state *k, s64 now)
{
	if (!k->repeat_key || !k->trusted || k->period_ns <= 0 || now < k->repeat_at)
		return 0;
	k->repeat_at = fj_sched_advance(k->repeat_at, k->period_ns, now, &k->skipped);
	k->repeats++;
	return k->repeat_key;
}
