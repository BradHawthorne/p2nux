/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * Endpoint scheduling for the host manager. Pure C, host-tested.
 * Times are nanoseconds on one monotonic clock.
 *
 * Frames come from hardware: the frame state machine runs 288 cycles per
 * millisecond from the same crystal as the kernel clock, so a poll schedule
 * keeps one phase against the frames for a whole boot. A transaction
 * launches only while the machine's ADDR reads 3..9; a launch that reaches
 * the gate outside that window waits for the next frame, and a whole
 * schedule can sit in that phase. A group controller
 * tracks where each endpoint's polls reach the gate and moves every
 * schedule together: the frames are shared, so the phase is too, and
 * per-endpoint corrections would let the endpoints wander into each
 * other's milliseconds. Endpoints of one interval share a slot and are polled
 * back to back in one wake (fj_sched_join), the second reaching the
 * gate a service later; the controller centres the span of their averages.
 * Endpoints of another interval attach whole milliseconds apart, so they share
 * one frame phase and do not queue behind each other.
 */
#ifndef FJ_USB_SCHED_H
#define FJ_USB_SCHED_H

#include "fruitjam_usb_wire.h"
#ifdef __KERNEL__
#include <linux/math64.h>
#define fj_div64(a, b)	div64_s64((a), (b))
#else
typedef int32_t s32;
typedef int64_t s64;
#define fj_div64(a, b)	((a) / (b))
#endif

/*
 * The slot after `due` on a schedule of `interval`, or the first one after
 * `now` when slots have already passed; passed slots are added to *missed.
 * Shared by typematic and endpoint polling.
 */
static inline s64 fj_sched_advance(s64 due, s64 interval, s64 now, u32 *missed)
{
	s64 next = due + interval;

	if (next <= now) {
		s64 gone = fj_div64(now - next, interval) + 1;

		next += gone * interval;
		if (missed)
			*missed += (u32)gone;
	}
	return next;
}

#define FJ_FRAME_NS		1000000ll
#define FJ_FRAME_CYCLES		288u
#define FJ_FRAME_PCS		12u	/* 12: frames are off */
#define FJ_FRAME_PC_SLOT0	3u	/* launches are allowed from this reading (cycle 3) ... */
#define FJ_FRAME_PC_LATEST	9u	/* ... through this one (to cycle 195; fruitjam_usb_hw.h) */
#define FJ_FRAME_SERVO_LATE_NS	1500000ll	/* a poll started this late was held up: its PC is not its phase */

/*
 * The frame program: mov, jmp, push (one cycle each), eight nop [31] slots, one nop [28]. A state machine's ADDR
 * advances when an instruction executes, before its delay cycles ("they take place after ... the program counter is
 * updated", RP2350 datasheet 11.4.2.2), so through a slot's delay it reads the next slot: reading 0 is the last
 * slot's 28 delay cycles and the mov, readings 1-3 one cycle each, and reading r >= 4 cycles 32r - 124 to 32r - 93.
 * The board's gate histograms show it - readings 1, 2 and 3 equal at a cycle each, 0 and 4 the wide ones - and a
 * controller that missed this read every slot 31 cycles late and closed the window a slot early.
 * fj_frame_read_cycle(r) is the first cycle at which ADDR reads r: -28 (the previous frame's cycle 260) for 0,
 * 260 for 12, the end of reading 11.
 */
static inline int fj_frame_read_cycle(unsigned int r)
{
	return r == 0u ? 260 - (int)FJ_FRAME_CYCLES : r < 4u ? (int)r : 32 * (int)r - 124;
}

/*
 * The group controller. Each endpoint keeps a running average of where its
 * polls reach the gate, in sixteenths of a cycle into the frame. Endpoints
 * differ by their wake and preparation (the board shows up to a few hundred
 * microseconds), so the controller looks at the span of the
 * averages: while it lies inside the safe region nothing moves; when it
 * leaves, every schedule shifts so the middle of the span lands on the
 * middle of the window, and every average is credited with the shift so it
 * is not applied twice. A span wider than the safe region is centred once
 * and then left alone (its shift is zero), so endpoints never tug. The
 * safe region, cycles 67..131, keeps 64 cycles (222 us) inside each edge of
 * the launch window, readings 3..9 (cycles 3 to 195), for one poll's jitter
 * around its average; a wider region let averages rest near an edge where
 * the tail of the jitter waited. Only endpoints that launch
 * belong to the group (fj_frame_track_fresh()).
 */
#define FJ_FRAME_TARGET_CYCLE	99u
#define FJ_FRAME_SAFE_FIRST	67u
#define FJ_FRAME_SAFE_LAST	131u
#define FJ_FRAME_TRACK_WEIGHT	8	/* a new position moves the average an eighth of the way */

struct fj_frame_track {
	s32 avg16;	/* sixteenths of a cycle, within half a frame of the target */
	bool valid;
};

/* x moved by whole frames to within half a frame of `near` (both in sixteenths of a cycle). */
static inline s32 fj_frame_near(s32 x, s32 near)
{
	const s32 frame = 16 * (s32)FJ_FRAME_CYCLES;

	while (x - near > frame / 2)
		x -= frame;
	while (x - near <= -frame / 2)
		x += frame;
	return x;
}

/* A poll that started `late` after its slot reached the gate at `pc`: fold it into the average. */
static inline void fj_frame_track(struct fj_frame_track *t, unsigned int pc, s64 late)
{
	s32 x;

	if (pc >= FJ_FRAME_PCS || late > FJ_FRAME_SERVO_LATE_NS)
		return;	/* frames off, or held up: the position is not the phase */
	x = 8 * (s32)(fj_frame_read_cycle(pc) + fj_frame_read_cycle(pc + 1u));	/* the middle of that reading */
	if (!t->valid) {
		t->avg16 = fj_frame_near(x, 16 * (s32)FJ_FRAME_TARGET_CYCLE);
		t->valid = true;
		return;
	}
	/*
	 * Unwrapped against the window's target, which is fixed in the frame, not against the average, which drifts: an
	 * average fallen to cycle 40 would read a poll reading 10 (cycle 212, past the window) as 116 cycles early, and
	 * the controller would move every schedule later still, and hunt.
	 */
	x = fj_frame_near(x, 16 * (s32)FJ_FRAME_TARGET_CYCLE);
	t->avg16 += (x - t->avg16) / FJ_FRAME_TRACK_WEIGHT;
}

/*
 * An endpoint whose last launch is four of its intervals old leaves the group (the manager forgets its track): its
 * average is where it last polled, not where it polls. A keyboard that launched 64 times at attach and then never
 * held the mouse's group at the frame's start with its stale average, where the gate closed on 48% of its launches.
 */
static inline bool fj_frame_track_fresh(s64 last_launch, s64 now, s64 interval)
{
	return last_launch && now - last_launch <= 4 * interval;
}

/*
 * The shift for every schedule (ns, negative is earlier) that brings the
 * tracked span back to the middle of the window, or 0 while it is safe.
 * Credits the shift to every average.
 */
static inline s64 fj_frame_group_correction(struct fj_frame_track *const *t, unsigned int n)
{
	const s32 frame = 16 * (s32)FJ_FRAME_CYCLES;
	s32 start = 0, span = frame, mid, shift;
	unsigned int i, j;

	/* the positions lie on a circle: the span is the shortest arc holding every average */
	for (i = 0; i < n; i++) {
		s32 widest = 0;

		if (!t[i]->valid)
			continue;
		for (j = 0; j < n; j++) {
			s32 d;

			if (!t[j]->valid)
				continue;
			d = fj_frame_near(t[j]->avg16 - t[i]->avg16, frame / 2);	/* 0 .. frame */
			if (d == frame)
				d = 0;
			if (d > widest)
				widest = d;
		}
		if (widest < span) {
			span = widest;
			start = t[i]->avg16;
		}
	}
	if (span == frame)
		return 0;	/* nothing tracked yet */
	mid = fj_frame_near(start + span / 2, 16 * (s32)FJ_FRAME_TARGET_CYCLE);
	if (mid - span / 2 >= 16 * (s32)FJ_FRAME_SAFE_FIRST && mid + (span + 1) / 2 <= 16 * (s32)FJ_FRAME_SAFE_LAST)
		return 0;
	shift = 16 * (s32)FJ_FRAME_TARGET_CYCLE - mid;
	for (i = 0; i < n; i++)
		if (t[i]->valid)
			t[i]->avg16 = fj_frame_near(t[i]->avg16 + shift, 16 * (s32)FJ_FRAME_TARGET_CYCLE);
	/* a sixteenth of a cycle is 1e6 / 4608 = 15625 / 72 ns; |shift| <= 4608 keeps the product in 32 bits */
	return (s64)(shift * 15625 / 72);
}

#define FJ_SCHED_PLACE_TRIES	32u

/*
 * The first slot for an endpoint attaching at `now`: from now + interval,
 * rounded up to a whole number of milliseconds after the first other
 * endpoint's schedule (so every schedule shares one frame phase and the
 * group controller can settle them all), the earliest such millisecond at least
 * `guard` away from every other endpoint's schedule, measured modulo that
 * endpoint's interval; the first candidate when none in reach is clear.
 */
static inline s64 fj_sched_place(s64 now, s64 interval, const s64 *due, const s64 *every, unsigned int n, s64 guard)
{
	s64 at = now + interval, first;
	unsigned int k, i;

	if (n) {
		s64 off = at - due[0], whole = fj_div64(off, FJ_FRAME_NS) * FJ_FRAME_NS;

		at = due[0] + (whole < off ? whole + FJ_FRAME_NS : whole);
	}
	first = at;
	for (k = 0; k < FJ_SCHED_PLACE_TRIES; k++, at += FJ_FRAME_NS) {
		for (i = 0; i < n; i++) {
			s64 d = at - due[i];

			d -= fj_div64(d, every[i]) * every[i];
			if (d < 0)
				d += every[i];
			if (d < guard || d > every[i] - guard)
				break;
		}
		if (i == n)
			return at;
	}
	return first;
}

/*
 * The first slot after `now` of the first endpoint whose schedule has the same interval, so the two are polled in
 * one wake; -1 when none has it. A slot at `now` itself is past: the joining endpoint's
 * first poll is a whole slot away, as fj_sched_place()'s is.
 */
static inline s64 fj_sched_join(s64 now, s64 interval, const s64 *due, const s64 *every, unsigned int n)
{
	unsigned int i;

	for (i = 0; i < n; i++)
		if (every[i] == interval)
			return due[i] > now ? due[i] : fj_sched_advance(due[i], interval, now, NULL);
	return -1;
}

/*
 * The hub's status read in a wake the polls took: not yet due; deferred, while the next poll (`first`, -1 with no
 * endpoint attached) is nearer than `room`; read; or read although the next poll is near, once it has waited `late`
 * past due. An endpoint polled every 1 or 2 ms never leaves `room`, and without the bound the hub's status - a
 * device's attach and detach - would wait for ever; with it the read delays
 * one poll by its own length, once a status period at most.
 */
enum fj_status_when { FJ_STATUS_NOT_DUE, FJ_STATUS_DEFER, FJ_STATUS_READ, FJ_STATUS_FORCED };

static inline enum fj_status_when fj_status_when(s64 now, s64 due, s64 first, s64 room, s64 late)
{
	if (now < due)
		return FJ_STATUS_NOT_DUE;
	if (first < 0 || first - now >= room)
		return FJ_STATUS_READ;
	return now - due < late ? FJ_STATUS_DEFER : FJ_STATUS_FORCED;
}

#endif
