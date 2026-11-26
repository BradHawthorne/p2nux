// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* Host tests: keyboard snapshot, trust and typematic (fruitjam_usb_kbd_state.c), endpoint scheduling (fruitjam_usb_sched.h). */
#include <stdio.h>
#include <string.h>
#include "fruitjam_usb_kbd_state.h"

static unsigned checks, failures;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define MS(x)	((s64)(x) * 1000000ll)
#define A	0x04
#define B	0x05
#define C	0x06

static void rep(u8 out[8], u8 mods, u8 k0, u8 k1)
{
	memset(out, 0, 8);
	out[0] = mods;
	out[2] = k0;
	out[3] = k1;
}

/* Service repeats every 1 ms over [from, to]; returns how many fired. */
static unsigned run(struct fj_kbd_state *k, s64 from, s64 to)
{
	unsigned n = 0;
	s64 t;

	for (t = from; t <= to; t += MS(1))
		n += fj_kbd_repeat_due(k, t) != 0;
	return n;
}

static void test_refresh_does_not_restart_repeat(void)
{
	struct fj_kbd_state k = { 0 };	/* reset keeps the counters: they start at zero like the kernel's static ports */
	u8 r[8], p[6];
	unsigned fired;

	fj_kbd_reset(&k);
	rep(r, 0, A, 0);
	CHECK(fj_kbd_report(&k, r, MS(0), p) == 1 && p[0] == A, "press a");
	CHECK(k.repeat_key == A && k.repeat_at == MS(400), "repeat armed at 400 ms");
	fired = run(&k, MS(1), MS(99));
	CHECK(fj_kbd_report(&k, r, MS(100), p) == 0, "unchanged refresh at 100 ms: no press");
	fired += run(&k, MS(100), MS(199));
	CHECK(fj_kbd_report(&k, r, MS(200), p) == 0, "refresh at 200 ms");
	fired += run(&k, MS(200), MS(299));
	CHECK(fj_kbd_report(&k, r, MS(300), p) == 0, "refresh at 300 ms");
	CHECK(k.repeat_at == MS(400), "refreshes did not move the deadline (%lld)", (long long)k.repeat_at);
	fired += run(&k, MS(300), MS(1400));
	CHECK(fired == 26, "repeats at 400, 440 .. 1400 ms: 26, got %u", fired);
	rep(r, 0, 0, 0);
	fj_kbd_report(&k, r, MS(1405), p);
	CHECK(run(&k, MS(1405), MS(3000)) == 0 && k.repeat_key == 0, "release stops repeat");
}

static void test_late_service_skips(void)
{
	struct fj_kbd_state k = { 0 };	/* reset keeps the counters: they start at zero like the kernel's static ports */
	u8 r[8], p[6];

	fj_kbd_reset(&k);
	rep(r, 0, A, 0);
	fj_kbd_report(&k, r, MS(0), p);
	CHECK(fj_kbd_repeat_due(&k, MS(400)) == A && k.repeat_at == MS(440), "first repeat on time");
	CHECK(fj_kbd_repeat_due(&k, MS(1000)) == A, "a late service repeats once");
	CHECK(k.repeat_at == MS(1040) && k.skipped == 14, "skipped 480 .. 1000 (14), next 1040: %lld skipped %u",
	      (long long)k.repeat_at, k.skipped);
	CHECK(fj_kbd_repeat_due(&k, MS(1000)) == 0, "no burst at the same instant");
}

static void test_reorder_modifiers_and_target_release(void)
{
	struct fj_kbd_state k = { 0 };	/* reset keeps the counters: they start at zero like the kernel's static ports */
	u8 r[8], p[6];

	fj_kbd_reset(&k);
	rep(r, 0, A, 0);
	fj_kbd_report(&k, r, MS(0), p);
	rep(r, 0, A, B);
	CHECK(fj_kbd_report(&k, r, MS(100), p) == 1 && p[0] == B && k.repeat_key == B && k.repeat_at == MS(500),
	      "b pressed while a held: b repeats from 500 ms");
	rep(r, 0, B, A);
	CHECK(fj_kbd_report(&k, r, MS(200), p) == 0 && k.repeat_key == B && k.repeat_at == MS(500), "reordered set changes nothing");
	rep(r, 0x02, B, A);
	CHECK(fj_kbd_report(&k, r, MS(250), p) == 0 && k.repeat_key == B && k.repeat_at == MS(500), "a modifier alone changes nothing");
	CHECK(fj_kbd_repeat_due(&k, MS(500)) == B && k.snap[0] == 0x02, "repeat uses the current modifiers");
	rep(r, 0x02, A, 0);
	fj_kbd_report(&k, r, MS(520), p);
	CHECK(k.repeat_key == 0 && fj_kbd_repeat_due(&k, MS(600)) == 0, "releasing the target stops repeat though a is held");
	CHECK(k.presses == 2 && k.releases == 1, "presses %u releases %u", k.presses, k.releases);
}

static void test_corrupt_inhibits_until_a_new_press(void)
{
	struct fj_kbd_state k = { 0 };	/* reset keeps the counters: they start at zero like the kernel's static ports */
	u8 r[8], p[6];

	fj_kbd_reset(&k);
	rep(r, 0, A, 0);
	fj_kbd_report(&k, r, MS(0), p);
	fj_kbd_corrupt(&k);
	CHECK(!k.trusted && k.repeat_key == 0 && fj_kbd_repeat_due(&k, MS(500)) == 0, "corrupt: no repeat");
	CHECK(fj_kbd_next_event(&k) == -1, "nothing scheduled while untrusted");
	CHECK(fj_kbd_report(&k, r, MS(600), p) == 0 && k.trusted && k.repeat_key == 0, "trust back, a still held: no press, no repeat");
	CHECK(run(&k, MS(600), MS(2000)) == 0, "a held across the gap never repeats");
	rep(r, 0, A, C);
	CHECK(fj_kbd_report(&k, r, MS(2000), p) == 1 && p[0] == C && k.repeat_key == C, "a new press repeats again");
	fj_kbd_corrupt(&k);
	rep(r, 0, 0, 0);
	CHECK(fj_kbd_report(&k, r, MS(2100), p) == 0 && k.repeat_key == 0 && k.releases == 2, "release seen after the gap");
}

static void test_rollover(void)
{
	struct fj_kbd_state k = { 0 };	/* reset keeps the counters: they start at zero like the kernel's static ports */
	u8 r[8], p[6];

	fj_kbd_reset(&k);
	rep(r, 0, A, 0);
	fj_kbd_report(&k, r, MS(0), p);
	memset(r + 2, FJ_KBD_ROLLOVER, 6);
	CHECK(fj_kbd_report(&k, r, MS(10), p) == 0 && k.snap[2] == A && k.repeat_key == A && k.rollovers == 1,
	      "ErrorRollOver leaves the snapshot and repeat alone");
}

static void test_sched_advance(void)
{
	u32 missed = 0;

	CHECK(fj_sched_advance(0, 10, 5, &missed) == 10 && missed == 0, "on time: the next slot");
	CHECK(fj_sched_advance(0, 10, 10, &missed) == 20 && missed == 1, "the next slot already now: skipped");
	missed = 0;
	CHECK(fj_sched_advance(100, 10, 1234, &missed) == 1240 && missed == 113, "far behind: 113 slots skipped, got %u", missed);
	CHECK(fj_sched_advance(0, 10, -5, NULL) == 10, "now before due");
}

/* What the frame machine's ADDR reads at time t when a frame started at `phase` (fj_frame_read_cycle()). */
static unsigned pc_at(s64 t, s64 phase)
{
	s64 into = (t - phase) % FJ_FRAME_NS;
	int cycle;
	unsigned r;

	if (into < 0)
		into += FJ_FRAME_NS;
	cycle = (int)(into * FJ_FRAME_CYCLES / FJ_FRAME_NS);
	if (cycle >= fj_frame_read_cycle(12))
		return 0;	/* the last slot's delay reads the mov */
	for (r = 0; r < 11 && fj_frame_read_cycle(r + 1) <= cycle; r++)
		;
	return r;
}

static void test_frame_program(void)
{
	struct fj_frame_track a = { 0 }, b = { 0 }, off = { 0 };
	struct fj_frame_track *const both[2] = { &a, &b };
	s64 c;
	int i;

	CHECK(fj_frame_read_cycle(0) == -28 && fj_frame_read_cycle(1) == 1 && fj_frame_read_cycle(3) == 3 && fj_frame_read_cycle(4) == 4 &&
	      fj_frame_read_cycle(9) == 164 && fj_frame_read_cycle(10) == 196 && fj_frame_read_cycle(12) == 260 &&
	      fj_frame_read_cycle(12) - fj_frame_read_cycle(0) == (int)FJ_FRAME_CYCLES,
	      "ADDR's readings: 0 for 29 cycles across the frame's start, 1-3 a cycle each, then eight of 32; 9 ends at cycle 195");
	CHECK(pc_at(0, 0) == 0 && pc_at(10417, 0) == 3 && pc_at(13889, 0) == 4 && pc_at(677084, 0) == 9 && pc_at(680556, 0) == 10 &&
	      pc_at(899306, 0) == 11 && pc_at(902778, 0) == 0 && pc_at(FJ_FRAME_NS - 1, 0) == 0 && pc_at(FJ_FRAME_NS, 0) == 0,
	      "ADDR model: a slot's delay reads the next slot");
	CHECK(fj_frame_near(16 * 273, 16 * 99) == 16 * (273 - 288) && fj_frame_near(16 * 1, 16 * 250) == 16 * 289, "positions unwrap near a reference");
	fj_frame_track(&off, 12, 600000);
	fj_frame_track(&off, 5, 2000000);
	CHECK(!off.valid, "frames off and held-up polls are not tracked");
	fj_frame_track(&a, 6, 600000);	/* reading 6, cycles 68-99: middle 84 */
	CHECK(a.valid && a.avg16 == 16 * 84, "the first position starts the average: %d", a.avg16);
	for (i = 0; i < 40; i++)
		fj_frame_track(&a, 7, 600000);	/* reading 7: middle 116 */
	CHECK(a.avg16 > 16 * 113 && a.avg16 <= 16 * 116, "the average follows a steady position: %d", a.avg16 / 16);
	fj_frame_track(&b, 6, 600000);	/* cycle 84 */
	CHECK(fj_frame_group_correction(both, 2) == 0 && a.avg16 > 16 * 113 && b.avg16 == 16 * 84, "a span inside the safe region: no shift");
	for (i = 0; i < 40; i++)
		fj_frame_track(&b, 9, 600000);	/* reading 9: middle 180, past the safe region */
	c = fj_frame_group_correction(both, 2);
	CHECK(c < 0 && c > -FJ_FRAME_NS / 2, "a span past the safe region moves every schedule earlier: %lld ns", (long long)c);
	CHECK((a.avg16 + b.avg16) / 2 > 16 * 97 && (a.avg16 + b.avg16) / 2 < 16 * 101 && a.avg16 < 16 * 99 && b.avg16 > 16 * 99,
	      "both averages are credited: the span is centred on the target (%d, %d)", a.avg16 / 16, b.avg16 / 16);
	CHECK(fj_frame_group_correction(both, 2) == 0, "and not shifted twice");
	a.avg16 = 16 * 270;
	b.avg16 = 16 * 10;	/* 28 cycles apart across the frame boundary, not 260 */
	c = fj_frame_group_correction(both, 2);
	CHECK(c == 1648 * 15625 / 72 && a.avg16 == 16 * 85 && b.avg16 == 16 * 113,
	      "a pair straddling the frame boundary is one short span, moved later together: %lld ns, %d, %d", (long long)c, a.avg16 / 16, b.avg16 / 16);
	a.avg16 = 16 * 20;
	b.avg16 = 16 * 150;	/* 130 cycles apart: wider than the safe region */
	c = fj_frame_group_correction(both, 2);
	CHECK(c > 0 && a.avg16 + b.avg16 == 2 * 16 * 99 && fj_frame_group_correction(both, 2) == 0,
	      "a span wider than the safe region is centred once and then left alone: no tug (%d, %d)", a.avg16 / 16, b.avg16 / 16);
}

enum controller_mode { CONTROLLER_OFF, CONTROLLER_GROUP, CONTROLLER_GROUP_STALE };

/*
 * Two endpoints on one manager thread, both polled every 10 ms and first due
 * `apart` ns apart, at every frame phase, with the latencies the board shows:
 * a poll starts 550 to 670 us after its slot (one in 25 held
 * up a further 1 to 3 ms) or when the thread finishes the poll before it,
 * reaches the frame gate 150 to 230 us after it starts (the second endpoint
 * `skew` ns later again), and takes 300 us more, or 700 us more when the
 * gate sleeps for the next frame. Returns the worst percentage, over all
 * phases, of polls after the first 24 that were not held up and reached the
 * gate outside readings 3..9, and in *moved the largest change, over all
 * phases, of the endpoints' offset from each other modulo the interval.
 * With `quiet`, the second endpoint stops launching after that many polls
 * (a keyboard gone quiet): CONTROLLER_GROUP forgets its track as the
 * manager does (fj_frame_track_fresh()), CONTROLLER_GROUP_STALE keeps it.
 */
static unsigned frame_waits(enum controller_mode mode, s64 apart, s64 skew, unsigned quiet, s64 *moved)
{
	unsigned worst = 0;
	s64 phase;
	u32 seed = 1;

	for (phase = 0; phase < FJ_FRAME_NS; phase += 7919) {
		s64 due[2] = { MS(5), MS(5) + apart }, launched[2] = { 0, 0 }, free_at = 0;
		struct fj_frame_track track[2] = { { 0 }, { 0 } };
		struct fj_frame_track *const tracks[2] = { &track[0], &track[1] };
		unsigned i, j, waits = 0, counted = 0, second = 0;

		for (i = 0; i < 224; i++) {
			unsigned e = due[1] < due[0], gate;
			s64 wake, start, at, end, late, c;

			if (e == 1 && quiet && second++ >= quiet) {
				due[1] += MS(10);	/* simulated: its slots pass without a launch */
				continue;
			}
			seed = seed * 1103515245u + 12345u;
			wake = due[e] + 550000 + (s64)((seed >> 8) % 120001u);
			if ((seed >> 20) % 25u == 0)
				wake += 1000000 + (s64)((seed >> 4) % 2000001u);
			start = wake > free_at ? wake : free_at;
			late = start - due[e];
			at = start + 150000 + (s64)((seed >> 12) % 80001u) + (e ? skew : 0);
			gate = pc_at(at, phase);
			end = at + 300000;
			if (gate < FJ_FRAME_PC_SLOT0 || gate > FJ_FRAME_PC_LATEST)
				end += 700000;
			if (i >= 24 && late <= FJ_FRAME_SERVO_LATE_NS) {
				counted++;
				waits += gate < FJ_FRAME_PC_SLOT0 || gate > FJ_FRAME_PC_LATEST;
			}
			free_at = end;
			due[e] = fj_sched_advance(due[e], MS(10), end, NULL);
			launched[e] = at;
			if (mode != CONTROLLER_OFF) {
				fj_frame_track(&track[e], gate, late);
				for (j = 0; j < 2 && mode == CONTROLLER_GROUP; j++)
					if (!fj_frame_track_fresh(launched[j], at, MS(10)))
						track[j].valid = false;
				c = fj_frame_group_correction(tracks, 2);
				due[0] += c;
				due[1] += c;
			}
		}
		if (counted && waits * 100 / counted > worst)
			worst = waits * 100 / counted;
		{
			s64 now = ((due[1] - due[0]) % MS(10) + MS(10)) % MS(10), was = apart % MS(10), d = now > was ? now - was : was - now;

			if (d > MS(5))
				d = MS(10) - d;
			if (d > *moved)
				*moved = d;
		}
	}
	return worst;
}

/*
 * The tracker unwraps a poll's position against the window's target, not its own average.
 * With the average fallen early (cycle 40), polls past the window (reading 10, cycle 212) must pull it later;
 * unwrapped against the average they read as 116 cycles early and pulled it earlier still, and the controller hunted.
 */
static void test_frame_track_late_reads_late(void)
{
	struct fj_frame_track t = { .avg16 = 16 * 40, .valid = true };
	s32 before = t.avg16;
	unsigned i;

	for (i = 0; i < 4; i++)
		fj_frame_track(&t, 10, 0);
	CHECK(t.avg16 > before, "polls reading 10 move an early average later: %d -> %d sixteenths", before, t.avg16);
	t.avg16 = 16 * 40;
	for (i = 0; i < 4; i++)
		fj_frame_track(&t, 0, 0);
	CHECK(t.avg16 < 16 * 40, "polls reading 0 (the frame's start) still read as early: %d sixteenths", t.avg16);
}

static void test_frame_controller(void)
{
	s64 moved = 0, ignored = 0;
	unsigned off = frame_waits(CONTROLLER_OFF, MS(5), 0, 0, &ignored);
	unsigned group = frame_waits(CONTROLLER_GROUP, MS(5), 0, 0, &moved);
	unsigned skew300 = frame_waits(CONTROLLER_GROUP, MS(5), 300000, 0, &moved);
	unsigned skew450 = frame_waits(CONTROLLER_GROUP, MS(5), 450000, 0, &moved);
	unsigned sub = frame_waits(CONTROLLER_GROUP, 3645000, 0, 0, &ignored);
	unsigned close = frame_waits(CONTROLLER_GROUP, 300000, 0, 0, &ignored);
	unsigned stale = frame_waits(CONTROLLER_GROUP_STALE, MS(5), 500000, 16, &ignored);
	unsigned fresh = frame_waits(CONTROLLER_GROUP, MS(5), 500000, 16, &ignored);

	CHECK(off >= 90, "without the controller some phase waits on nearly every poll (a phase set at boot): worst %u%%", off);
	CHECK(group == 0 && skew300 == 0 && moved == 0,
	      "the group controller, endpoints whole milliseconds apart: no poll that was not held up waits, even with one endpoint 300 us slower "
	      "(%u%%, %u%%), and placement is kept exactly (moved %lld ns)", group, skew300, (long long)moved);
	/* a per-poll band correction waited on half one port's polls with this placement on the board; on the frame circle it is a 355 us arc */
	CHECK(sub <= 2, "endpoints 3.645 ms apart (the board's first placement) are 355 us apart around the frame, and the group fits them: worst %u%%",
	      sub);
	CHECK(close >= 5, "endpoints placed 300 us apart queue behind each other and wait whatever the controller does: worst %u%%", close);
	/* a keyboard that stops launching after attach: its track, kept, held the mouse off-centre on the board */
	CHECK(fresh < stale && fresh <= 2, "an endpoint 500 us slower that stops launching leaves the group: worst %u%% forgotten, %u%% kept",
	      fresh, stale);
	printf("frame controller model, worst waits: off %u%%, group %u%%, one endpoint 300 us slower %u%%, 450 us slower %u%%; "
	       "3.645 ms apart %u%%, 300 us apart %u%%; a quiet endpoint 500 us slower forgotten %u%%, kept %u%%\n",
	       off, group, skew300, skew450, sub, close, fresh, stale);
}

static void test_place(void)
{
	s64 due[2] = { MS(1000), 0 }, every[2] = { MS(10), MS(10) };
	s64 at;

	CHECK(fj_sched_place(MS(2000), MS(10), due, every, 0, MS(3)) == MS(2010), "alone: now + interval");
	at = fj_sched_place(MS(2000), MS(10), due, every, 1, MS(3));
	CHECK(at == MS(2013), "clear of a schedule on the same milliseconds: 2013, got %lld", (long long)at);
	at = fj_sched_place(MS(2000) + 400000, MS(10), due, every, 1, MS(3));
	CHECK(at == MS(2013), "a new endpoint takes the other schedule's frame phase, not its own attach time: 2013, got %lld", (long long)at);
	due[0] = MS(1000) + 300000;
	at = fj_sched_place(MS(2000), MS(10), due, every, 1, MS(3));
	CHECK(at == MS(2013) + 300000 && (at - due[0]) % MS(1) == 0, "whole milliseconds after the other schedule: got %lld", (long long)at);
	due[0] = MS(1000);
	due[1] = MS(1005);
	at = fj_sched_place(MS(2000), MS(10), due, every, 2, MS(3));
	CHECK(at == MS(2010), "no clear millisecond: now + interval, got %lld", (long long)at);
	due[1] = MS(1006);
	at = fj_sched_place(MS(2000), MS(10), due, every, 2, MS(2));
	CHECK(at == MS(2012), "two others at 0 and 6 ms, guard 2: 2012, got %lld", (long long)at);
	at = fj_sched_place(MS(3), MS(10), due, every, 1, MS(3));
	CHECK(at == MS(13), "a schedule in the future counts backwards too: 13 is 3 ms clear of 1000, got %lld", (long long)at);
}

static void test_join(void)
{
	s64 due[2] = { MS(1000) + 300000, MS(1004) }, every[2] = { MS(8), MS(10) };
	s64 at;

	CHECK(fj_sched_join(MS(2000), MS(10), due, every, 0) == -1, "alone: nothing to join");
	at = fj_sched_join(MS(2000), MS(10), due, every, 2);
	CHECK(at == MS(2004), "the slot of the endpoint with the same interval, the first after now: 2004, got %lld",
	      (long long)at);
	CHECK(fj_sched_join(MS(2000), MS(4), due, every, 2) == -1, "no endpoint with that interval: -1");
	at = fj_sched_join(MS(2000), MS(8), due, every, 2);
	CHECK(at == MS(2000) + 300000 + MS(8) - MS(8) && (at - due[0]) % MS(8) == 0 && at > MS(2000),
	      "on the 8 ms schedule's own phase, after now: got %lld", (long long)at);
	due[1] = MS(2004);
	CHECK(fj_sched_join(MS(2000), MS(10), due, every, 2) == MS(2004), "a slot still ahead is joined as it is");
	CHECK(fj_sched_join(MS(2004), MS(10), due, every, 2) == MS(2014), "a slot at now is past: the next one");
}

static void test_status_when(void)
{
	const s64 room = MS(2), late = MS(63), due = MS(1000);
	s64 now;
	unsigned int deferred = 0;

	CHECK(fj_status_when(MS(999), due, -1, room, late) == FJ_STATUS_NOT_DUE, "before due: nothing");
	CHECK(fj_status_when(due, due, -1, room, late) == FJ_STATUS_READ, "no endpoint: read at due");
	CHECK(fj_status_when(due, due, due + MS(5), room, late) == FJ_STATUS_READ, "the next poll 5 ms away: room");
	CHECK(fj_status_when(due, due, due + MS(1), room, late) == FJ_STATUS_DEFER, "the next poll 1 ms away: wait");
	/* an endpoint every 1 ms: the next poll is always 1 ms away, and the read is forced at 63 ms, not never */
	for (now = due; fj_status_when(now, due, now + MS(1), room, late) == FJ_STATUS_DEFER; now += MS(1))
		deferred++;
	CHECK(deferred == 63 && now == due + late, "a 1 ms endpoint defers it 63 times, then it is read: %u, at +%lld us",
	      deferred, (long long)((now - due) / 1000));
	CHECK(fj_status_when(due + late, due, due + late + MS(1), room, late) == FJ_STATUS_FORCED, "forced, and said so");
	CHECK(fj_status_when(due + MS(500), due, due + MS(500) + 500000, room, late) == FJ_STATUS_FORCED, "and later still");
}

static void test_transitions(void)
{
	struct fj_kbd_change c[FJ_KBD_CHANGES_MAX];
	u8 from[8] = { 0x02, 0, A, B, 0, 0, 0, 0 }, to[8] = { 0x01, 0, B, C, 0, 0, 0, 0 }, held[FJ_KBD_HELD_MAX];
	u8 full[8] = { 0xff, 0, A, B, C, 0x07, 0x08, 0x09 }, none[8] = { 0 };
	unsigned n = fj_kbd_transitions(from, to, c);

	CHECK(n == 4 && !c[0].pressed && c[0].usage == A, "releases first: a (%u changes)", n);
	CHECK(c[1].pressed && c[1].usage == 0xe0 && !c[2].pressed && c[2].usage == 0xe1, "modifiers as usages: LeftCtrl down, LeftShift up");
	CHECK(c[3].pressed && c[3].usage == C, "presses last: c");
	CHECK(fj_kbd_transitions(to, to, c) == 0, "an unchanged or reordered set gives nothing");
	CHECK(fj_kbd_transitions(none, full, c) == FJ_KBD_HELD_MAX, "every modifier and six keys: 14 changes");
	CHECK(fj_kbd_transitions(full, none, c) == FJ_KBD_HELD_MAX && !c[13].pressed, "and back");
	CHECK(fj_kbd_held(to, held) == 3 && held[0] == 0xe0 && held[1] == B && held[2] == C, "held: modifiers first");
}

static void test_typematic_settings(void)
{
	struct fj_kbd_state k = { 0 };
	u8 r[8], p[6];

	fj_kbd_reset(&k);
	CHECK(k.delay_ns == MS(400) && k.period_ns == MS(40), "reset sets 400/40 ms");
	k.delay_ns = MS(250);
	k.period_ns = MS(33);
	rep(r, 0, A, 0);
	fj_kbd_report(&k, r, MS(0), p);
	CHECK(k.repeat_at == MS(250) && fj_kbd_next_event(&k) == MS(250), "the set delay arms the repeat");
	CHECK(run(&k, MS(0), MS(249)) == 0, "nothing before the delay");
	CHECK(fj_kbd_repeat_due(&k, MS(250)) == A && k.repeat_at == MS(283), "then the set period");

	/* A period of 0 repeats nothing and asks for no wake, even with a key already repeating. */
	k.period_ns = 0;
	CHECK(fj_kbd_repeat_due(&k, MS(300)) == 0 && fj_kbd_next_event(&k) == -1, "period 0 mid-repeat: no repeat, no wake");
	fj_kbd_reset(&k);
	k.period_ns = 0;
	rep(r, 0, B, 0);
	CHECK(fj_kbd_report(&k, r, MS(0), p) == 1 && k.repeat_key == 0 && fj_kbd_next_event(&k) == -1,
	      "period 0: the press is reported, nothing armed");
	CHECK(run(&k, MS(0), MS(2000)) == 0, "and nothing repeats");
}

int main(void)
{
	test_refresh_does_not_restart_repeat();
	test_late_service_skips();
	test_reorder_modifiers_and_target_release();
	test_corrupt_inhibits_until_a_new_press();
	test_rollover();
	test_sched_advance();
	test_frame_program();
	test_frame_track_late_reads_late();
	test_frame_controller();
	test_place();
	test_join();
	test_status_when();
	test_transitions();
	test_typematic_settings();
	printf("test_kbd_state: %u checks, %u failures\n", checks, failures);
	return failures ? 1 : 0;
}
