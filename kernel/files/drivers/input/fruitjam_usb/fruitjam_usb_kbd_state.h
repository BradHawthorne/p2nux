/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * A boot keyboard's state for the host manager: the last trusted snapshot,
 * whether it can be trusted, and typematic repeat. Pure C, host-tested.
 * Times are nanoseconds on one monotonic clock.
 *
 * Rules:
 * - Only a real transition moves the repeat target: a newly pressed usage
 *   becomes the target and starts the delay. A report that repeats or
 *   reorders the held set, or only changes modifiers, changes nothing.
 * - Releasing the target stops repeat, even if other keys stay held.
 * - A reply that cannot be trusted (corrupt, or lost after the hardware
 *   handshake) marks the snapshot untrusted and stops repeat. The next
 *   valid report restores trust but does not resume repeat: keys held
 *   across the gap must be pressed again. A snapshot restores state, not
 *   the transitions that happened while it was missing.
 * - An ErrorRollOver report (usage 1) says nothing about which keys are
 *   held; it leaves the snapshot as it was.
 * - Repeats keep a nominal schedule; a late service skips repeats that are
 *   already past rather than bursting them.
 */
#ifndef FJ_KBD_STATE_H
#define FJ_KBD_STATE_H

#include "fruitjam_usb_sched.h"

#define FJ_KBD_REPEAT_DELAY_NS	400000000ll
#define FJ_KBD_REPEAT_RATE_NS	40000000ll
#define FJ_KBD_ROLLOVER		1u

struct fj_kbd_state {
	u8 snap[8];		/* last trusted report: modifiers, reserved, six usages */
	bool trusted;
	u8 repeat_key;		/* 0: nothing repeats */
	s64 repeat_at;		/* the next nominal repeat */
	s64 delay_ns, period_ns;	/* typematic: reset sets the defaults; a period of 0 repeats nothing */
	u32 presses, releases, repeats, skipped, untrusted, rollovers;
};

void fj_kbd_reset(struct fj_kbd_state *k);	/* attach or detach: nothing held, trusted */
/* A valid report. Newly pressed usages go to presses[] in report order; returns how many. */
unsigned int fj_kbd_report(struct fj_kbd_state *k, const u8 report[8], s64 now, u8 presses[6]);
void fj_kbd_corrupt(struct fj_kbd_state *k);
/* The usage to repeat now, or 0; advances the nominal schedule. The modifiers are snap[0]. */
u8 fj_kbd_repeat_due(struct fj_kbd_state *k, s64 now);
/*
 * Key transitions between two boot reports, for key event consumers:
 * releases first, then modifier changes (HID usages
 * 0xE0-0xE7), then presses. `to` must be a real report, not ErrorRollOver.
 * Returns how many were written to out (at most FJ_KBD_CHANGES_MAX).
 */
#define FJ_KBD_CHANGES_MAX	20u
#define FJ_KBD_HELD_MAX		14u
#define FJ_KBD_MODIFIER_USAGE	0xe0u
struct fj_kbd_change {
	u8 pressed;	/* 1 press, 0 release */
	u8 usage;
};
unsigned int fj_kbd_transitions(const u8 from[8], const u8 to[8], struct fj_kbd_change out[FJ_KBD_CHANGES_MAX]);
/* The usages held in a report, modifiers first. Returns how many (at most FJ_KBD_HELD_MAX). */
unsigned int fj_kbd_held(const u8 report[8], u8 usages[FJ_KBD_HELD_MAX]);

/* When the next repeat falls due, or -1 when nothing repeats. */
static inline s64 fj_kbd_next_event(const struct fj_kbd_state *k)
{
	return (k->repeat_key && k->trusted && k->period_ns > 0) ? k->repeat_at : -1;
}

#endif
