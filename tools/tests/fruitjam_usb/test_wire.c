// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * Host tests for the USB wire engine (fruitjam_usb_wire.c): packet vectors,
 * stuffing bounds, packing, clock-derived timing, and an analogue model of the
 * PIO receiver at a given clk_sys against a device clock that is off by up to
 * 1.5 %. The model reproduces an earlier PIO-USB host for this chip at 384 MHz
 * (control) and must refuse that host's constants at 324 MHz.
 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fruitjam_usb_wire.h"

static unsigned failures, checks;

#define CHECK(cond, ...)                                                       \
	do {                                                                   \
		checks++;                                                      \
		if (!(cond)) {                                                 \
			failures++;                                            \
			printf("FAIL %s:%d: ", __func__, __LINE__);            \
			printf(__VA_ARGS__);                                   \
			printf("\n");                                          \
		}                                                              \
	} while (0)

static u32 rng = 0x2545f491;

static u32 next_random(void)
{
	rng ^= rng << 13;
	rng ^= rng >> 17;
	rng ^= rng << 5;
	return rng;
}

static double unit_random(void)
{
	return (next_random() & 0xffffff) / (double)0x1000000;
}

static bool bytes_are(const u8 *got, size_t n, const char *hex)
{
	if (strlen(hex) != 3 * n - 1)
		return false;
	for (size_t i = 0; i < n; i++) {
		unsigned v;

		if (sscanf(hex + 3 * i, "%2x", &v) != 1 || got[i] != v)
			return false;
	}
	return true;
}

static void test_vectors(void)
{
	u8 p[FJ_USB_PACKET_MAX], s[8];

	CHECK(fj_usb_token(p, FJ_USB_PID_SETUP, 0, 0) == 3 && bytes_are(p, 3, "2d 00 10"), "SETUP 0/0");
	CHECK(fj_usb_token(p, FJ_USB_PID_IN, 1, 1) == 3 && bytes_are(p, 3, "69 81 58"), "IN 1/1");
	CHECK(fj_usb_token(p, FJ_USB_PID_OUT, 0x3a, 0xa) == 3 && bytes_are(p, 3, "e1 3a 3d"), "OUT 3a/a (spec CRC 11100)");
	CHECK(fj_usb_sof(p, 0x7ff) == 3 && bytes_are(p, 3, "a5 ff 47"), "SOF 7ff");
	CHECK(fj_usb_sof(p, 0x001) == 3 && bytes_are(p, 3, "a5 01 e8"), "SOF 001");
	fj_usb_setup(s, 0x80, FJ_USB_REQ_GET_DESCRIPTOR, 0x0100, 0, 18);
	CHECK(fj_usb_data(p, FJ_USB_PID_DATA0, s, 8) == 11 &&
	      bytes_are(p, 11, "c3 80 06 00 01 00 00 12 00 e0 f4"), "GET_DESCRIPTOR(18) DATA0");
	CHECK(fj_usb_crc16_ok(p + 1, 10), "residual accepts a good DATA0");
	p[5] ^= 0x10;
	CHECK(!fj_usb_crc16_ok(p + 1, 10), "residual rejects one flipped bit");
	CHECK(fj_usb_data(p, FJ_USB_PID_DATA1, NULL, 0) == 3 && bytes_are(p, 3, "4b 00 00"), "zero-length DATA1");
	CHECK(fj_usb_crc16_ok(p + 1, 2), "zero-length residual");
	CHECK(!fj_usb_crc16_ok(p + 1, 1), "too short for a CRC");
	CHECK(fj_usb_pid_ok(0xd2) && !fj_usb_pid_ok(0xd3), "PID check nibble");
}

/* Line states from an independent encoder written from USB 2.0 7.1.8/7.1.9 (J, K, 0 = SE0). */
static void test_line_vectors(void)
{
	static const struct {
		const char *hex, *line;
	} v[] = {
		{ "2d 00 10", "KJKJKJKKKJJJKKJKJKJKJKJKJKJKKJKJ00" },
		{ "4b ff ff ff ff", "KJKJKJKKKKJJKJJKKKKKKKJJJJJJJKKKKKKKJJJJJJJKKKKKKKJJJ00" },
	};

	for (size_t i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
		u8 pkt[8], st[64], out[8];
		size_t len = (strlen(v[i].hex) + 1) / 3, n, want = strlen(v[i].line);
		bool same = true;

		for (size_t k = 0; k < len; k++) {
			unsigned b;

			sscanf(v[i].hex + 3 * k, "%2x", &b);
			pkt[k] = (u8)b;
		}
		n = fj_usb_states_packet(st, sizeof(st), 0, pkt, len, 1);
		for (size_t k = 0; k < want && k < n; k++)
			same &= st[k] == (v[i].line[k] == 'J' ? FJ_USB_J : v[i].line[k] == 'K' ? FJ_USB_K : FJ_USB_SE0);
		CHECK(n == want && same, "encode %s: %zu states, want %zu", v[i].hex, n, want);
		for (size_t k = 0; k < want; k++)
			st[k] = v[i].line[k] == 'J' ? FJ_USB_J : v[i].line[k] == 'K' ? FJ_USB_K : FJ_USB_SE0;
		CHECK(fj_usb_packet(out, sizeof(out), st, want, 0) == (int)len && !memcmp(out, pkt, len),
		      "decode %s", v[i].hex);
	}

	/* Malformed lines that would otherwise decode to a valid SETUP token. */
	static const struct {
		const char *what, *line;
	} bad[] = {
		{ "sync c0", "KJKJKJJJJKKKJJKJKJKJKJKJKJKJJKJK00" },
		{ "3 trailing bits", "KJKJKJKKKJJJKKJKJKJKJKJKJKJKKJKJJKK00" },
	};
	for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		u8 st[64], out[8];
		size_t n = strlen(bad[i].line);

		for (size_t k = 0; k < n; k++)
			st[k] = bad[i].line[k] == 'J' ? FJ_USB_J : bad[i].line[k] == 'K' ? FJ_USB_K : FJ_USB_SE0;
		CHECK(fj_usb_packet(out, sizeof(out), st, n, 0) == FJ_USB_EFRAME, "%s refused", bad[i].what);
	}
}

static void test_states_bounds(void)
{
	u8 pkt[FJ_USB_PACKET_MAX], st[16 * FJ_USB_PACKET_STATES(FJ_USB_PACKET_MAX)];

	for (size_t len = 1; len <= FJ_USB_PACKET_MAX; len++) {
		for (unsigned repeat = 1; repeat <= 8; repeat += 7) {
			size_t n, bound = repeat * FJ_USB_PACKET_STATES(len);

			memset(pkt, 0xff, len);	/* worst-case stuffing */
			pkt[0] = fj_usb_pid_byte(FJ_USB_PID_DATA1);
			n = fj_usb_states_packet(st, bound, 0, pkt, len, repeat);
			CHECK(n && n <= bound, "len %zu repeat %u: %zu states, bound %zu", len, repeat, n, bound);
			CHECK(n % repeat == 0 && st[n - 1] == FJ_USB_SE0 && st[n - 2 * repeat] == FJ_USB_SE0,
			      "len %zu repeat %u ends in 2 SE0 bits", len, repeat);
			CHECK(fj_usb_states_packet(st, n - 1, 0, pkt, len, repeat) == 0,
			      "len %zu repeat %u: one short must refuse, not truncate", len, repeat);
			CHECK(fj_usb_states_packet(st, n + 5, 5, pkt, len, repeat) == n + 5,
			      "len %zu repeat %u appends after existing states", len, repeat);
		}
	}
	CHECK(fj_usb_states_idle(st, 4, 2, 3) == 0, "idle overflow refused");
	CHECK(fj_usb_states_idle(st, 5, 2, 3) == 5 && st[4] == FJ_USB_RELEASED, "idle appends released");
	CHECK(fj_usb_states_packet(st, 10, 11, pkt, 1, 1) == 0, "n beyond max refused");
}

static void test_pack(void)
{
	const u8 st[] = { FJ_USB_K, FJ_USB_J, FJ_USB_SE0, FJ_USB_RELEASED,
			  FJ_USB_K, FJ_USB_K, FJ_USB_J, FJ_USB_SE0, FJ_USB_J };
	u32 w[3];

	CHECK(fj_usb_pack(w, 3, st, 8) == 2, "8 states + release = 2 words");
	CHECK(w[0] == 0x37bb037bu, "entries (dirs 3, pins) low first: %08x", w[0]);
	CHECK(w[1] == 0, "trailing release word is zero");
	CHECK(fj_usb_pack(w, 2, st, 9) == 2 && (w[1] & 0xf) == 0x7 && (w[1] >> 4) == 0, "9th state then release");
	CHECK(fj_usb_pack(w, 1, st, 8) == 0, "overflow refused");
}

static void test_timing(void)
{
	static const struct {
		u32 hz;
		bool ok;
		u8 cpb, spb, tx, lead, sample;
	} t[] = {
		{ 384000000, true, 32, 4, 30, 2, 7 },
		{ 324000000, true, 27, 3, 25, 2, 8 },
		{ 252000000, true, 21, 3, 19, 1, 6 },
		{ 240000000, true, 20, 4, 18, 0, 4 },
		{ 288000000, true, 24, 4, 22, 1, 5 },	/* 3 and 4 both divide: prefer 4 */
		{ 264000000, false, 0, 0, 0, 0, 0 }, { 300000000, false, 0, 0, 0, 0, 0 },
		{ 396000000, false, 0, 0, 0, 0, 0 }, { 125000000, false, 0, 0, 0, 0, 0 },
	};

	for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
		struct fj_usb_timing g = { 0 };
		bool ok = fj_usb_timing(t[i].hz, &g);

		CHECK(ok == t[i].ok, "%u Hz accepted=%d", t[i].hz, ok);
		if (ok && t[i].ok)
			CHECK(g.cycles_per_bit == t[i].cpb && g.samples_per_bit == t[i].spb &&
			      g.tx_delay == t[i].tx && g.rx_lead_delay == t[i].lead &&
			      g.rx_sample_delay == t[i].sample,
			      "%u Hz: cpb %u spb %u tx %u lead %u sample %u", t[i].hz,
			      g.cycles_per_bit, g.samples_per_bit, g.tx_delay, g.rx_lead_delay, g.rx_sample_delay);
	}
}

/* ---- Analogue receiver model ---- */

struct seg {
	double t;
	u8 state;
};

#define MAX_SEGS 4096
static struct seg wave[MAX_SEGS];
static size_t nwave;

static void wave_add(double t, u8 state)
{
	if (nwave < MAX_SEGS)
		wave[nwave++] = (struct seg){ t, state };
}

/* Append line states sent at @bit seconds from @t; returns the end time. */
static double wave_states(double t, const u8 *st, size_t n, double bit,
			  double xover, u8 glitch)
{
	u8 prev = nwave ? wave[nwave - 1].state : FJ_USB_J;

	for (size_t i = 0; i < n; i++, t += bit) {
		u8 s = st[i] == FJ_USB_RELEASED ? FJ_USB_J : st[i];

		if (s == prev)
			continue;
		if (xover > 0 && s != FJ_USB_SE0 && prev != FJ_USB_SE0) {
			wave_add(t, glitch);
			wave_add(t + xover, s);
		} else {
			wave_add(t, s);
		}
		prev = s;
	}
	return t;
}

struct receiver {
	double clk_hz;
	unsigned spb, lead, sample;
};

/*
 * Run the PIO program over the waveform: `wait 0 pin 0` on D+ low, `nop
 * [lead]`, then `in pins,2 [sample]` forever, 16 samples a word.
 */
static size_t sample_wave(const struct receiver *rx, double t_end, u32 *words,
			  size_t max_words)
{
	const double tc = 1.0 / rx->clk_hz;
	size_t seg = 0, nw = 0, k = 0;
	double c;

	for (c = 0;; c++) {
		double t = c * tc;

		if (t > t_end)
			return 0;
		while (seg + 1 < nwave && wave[seg + 1].t <= t)
			seg++;
		if (wave[seg].t <= t && !(wave[seg].state & 1))
			break;
	}
	memset(words, 0, max_words * sizeof(*words));
	for (c += 2 + rx->lead; c * tc < t_end && nw < max_words; c += rx->sample + 1) {
		double t = c * tc;

		while (seg + 1 < nwave && wave[seg + 1].t <= t)
			seg++;
		words[nw] |= (u32)wave[seg].state << (2 * k);
		if (++k == 16) {
			k = 0;
			nw++;
		}
	}
	return nw;
}

struct link {
	double bit, dev_ppm, xover;	/* nominal bit time of this link */
	u8 glitch;
	bool with_token;		/* full speed: our token is in the capture too */
};

/*
 * One capture: our token (aligned to the clock), then the device's reply at its
 * own clock after a random turnaround. Returns true if both decode exactly.
 */
static bool exchange(const struct receiver *rx, const struct link *l,
		     const u8 *reply, size_t reply_len, int *why)
{
	u8 tok[3], st[8 * FJ_USB_PACKET_STATES(FJ_USB_PACKET_MAX)], got[16];
	u8 states[4096];
	u32 words[256];
	size_t n, nw, ns;
	double t = (3.0 + unit_random()) * l->bit;
	int len;
	unsigned index = 0;

	nwave = 0;
	wave_add(0, FJ_USB_J);
	fj_usb_token(tok, FJ_USB_PID_IN, 2, 1);
	if (l->with_token) {
		n = fj_usb_states_packet(st, sizeof(st), 0, tok, 3, 1);
		t = wave_states(t, st, n, l->bit, 0, 0);
		wave_add(t, FJ_USB_J);
		t += (2.0 + 4.5 * unit_random()) * l->bit;
		index = 1;
	}
	const double bit = l->bit;
	n = fj_usb_states_packet(st, sizeof(st), 0, reply, reply_len, 1);
	t = wave_states(t, st, n, bit * (1.0 + l->dev_ppm * 1e-6), l->xover, l->glitch);
	wave_add(t, FJ_USB_J);
	t += 12 * bit;

	nw = sample_wave(rx, t, words, sizeof(words) / sizeof(words[0]));
	ns = fj_usb_recover(states, sizeof(states), words, nw, rx->spb);
	*why = 0;
	if (l->with_token) {
		len = fj_usb_packet(got, sizeof(got), states, ns, 0);
		if (len != 3 || memcmp(got, tok, 3)) {
			*why = len < 0 ? len : -10;
			return false;
		}
	}
	len = fj_usb_packet(got, sizeof(got), states, ns, index);
	if (len != (int)reply_len || memcmp(got, reply, reply_len)) {
		*why = len < 0 ? len : -11;
		return false;
	}
	return true;
}

static void make_reply(u8 *pkt, size_t *len, unsigned kind)
{
	u8 payload[8];
	size_t n = next_random() % 9;

	switch (kind % 6) {
	case 0: memset(payload, 0xff, n = 8); break;	/* maximal stuffing */
	case 1: memset(payload, 0x00, n = 8); break;	/* idle boot report */
	case 2: memset(payload, 0x7f, n = 8); break;
	case 3: memset(payload, 0xfe, n = 8); break;
	default:
		for (size_t i = 0; i < n; i++)
			payload[i] = (u8)next_random();
	}
	*len = fj_usb_data(pkt, (kind & 1) ? FJ_USB_PID_DATA1 : FJ_USB_PID_DATA0, payload, n);
}

/* Sweep device clock, glitches and turnaround for one receiver; returns passes. */
static unsigned sweep(const struct receiver *rx, double bit, double xover,
		      bool with_token, unsigned *total, int *first_why)
{
	static const double ppm[] = { -15000, -5000, -2500, 0, 2500, 5000, 15000 };
	static const u8 glitch[] = { FJ_USB_SE0, 3 };
	unsigned pass = 0;

	*total = 0;
	*first_why = 0;
	for (size_t p = 0; p < sizeof(ppm) / sizeof(ppm[0]); p++) {
		for (unsigned g = 0; g < 3; g++) {
			for (unsigned trial = 0; trial < 30; trial++) {
				struct link l = {
					.bit = bit, .dev_ppm = ppm[p], .with_token = with_token,
					.xover = g ? xover : 0, .glitch = g ? glitch[g - 1] : 0,
				};
				u8 reply[FJ_USB_PACKET_MAX];
				size_t len;
				int why;

				make_reply(reply, &len, trial);
				(*total)++;
				if (exchange(rx, &l, reply, len, &why))
					pass++;
				else if (!*first_why)
					*first_why = why;
			}
		}
	}
	return pass;
}

static void test_receiver_model(void)
{
	/* Crossover glitch widths: ~1.5 ns at full speed, ~30 ns at low speed. */
	const double fs_bit = 1.0 / 12e6, ls_bit = 1.0 / 1.5e6, fs_x = 1.5e-9, ls_x = 30e-9;
	struct fj_usb_timing t;
	unsigned total, pass;
	int why;

	/* Control: the earlier host's constants at its own 384 MHz. */
	struct receiver earlier384 = { 384e6, 4, 32 / 8, 32 / 4 - 1 };
	pass = sweep(&earlier384, fs_bit, fs_x, true, &total, &why);
	printf("model  384 MHz earlier constants (4x, lead 4, sample 7): %u/%u\n", pass, total);
	CHECK(pass == total, "control: the earlier constants at 384 must decode (first error %d)", why);

	/* The same formulas at 324 MHz. */
	struct receiver earlier324 = { 324e6, 4, 27 / 8, 27 / 4 - 1 };
	pass = sweep(&earlier324, fs_bit, fs_x, true, &total, &why);
	printf("model  324 MHz earlier constants (4x, lead 3, sample 5): %u/%u\n", pass, total);
	CHECK(pass < total / 2, "negative control: the earlier constants at 324 must fail");

	/* The engine's derivation, full speed and low speed (RX divider 8). */
	CHECK(fj_usb_timing(324000000, &t), "324 MHz timing");
	struct receiver fs = { 324e6, t.samples_per_bit, t.rx_lead_delay, t.rx_sample_delay };
	pass = sweep(&fs, fs_bit, fs_x, true, &total, &why);
	printf("model  324 MHz engine FS (%ux, lead %u, sample %u): %u/%u\n",
	       t.samples_per_bit, t.rx_lead_delay, t.rx_sample_delay, pass, total);
	CHECK(pass == total, "engine timing at 324 FS (first error %d)", why);

	struct receiver ls = { 324e6 / 8, t.samples_per_bit, t.rx_lead_delay, t.rx_sample_delay };
	pass = sweep(&ls, ls_bit, ls_x, false, &total, &why);
	printf("model  324 MHz engine LS behind hub, RX div 8: %u/%u\n", pass, total);
	CHECK(pass == total, "engine timing at 324 LS (first error %d)", why);

	/* Margin: how much of the lead range decodes the aligned first packet. */
	printf("margin 324 MHz FS lead sweep:");
	for (unsigned lead = 0; lead < 9; lead++) {
		struct receiver r = { 324e6, 3, lead, 8 };

		pass = sweep(&r, fs_bit, fs_x, true, &total, &why);
		printf(" %u:%u", lead, pass * 100 / total);
	}
	printf(" (%% of %u)\n", total);
}

/* Recover must survive a stream that fills its output, and packets without an end. */
static void test_recover_edges(void)
{
	u8 st[64], out[16];
	u32 w[4];
	size_t n;

	memset(w, 0x55, sizeof(w));	/* idle J */
	CHECK(fj_usb_recover(st, sizeof(st), w, 4, 3) == 0, "idle yields nothing");
	w[0] = 0xaaaaaaaau;		/* K from the first sample, no end */
	n = fj_usb_recover(st, sizeof(st), w, 1, 3);
	CHECK(fj_usb_packet(out, sizeof(out), st, n, 0) == FJ_USB_ENOPKT, "no end marker is not a packet");
	CHECK(fj_usb_recover(st, 3, w, 4, 3) <= 3, "output bound respected");
	CHECK(fj_usb_recover(st, sizeof(st), w, 4, 1) == 0, "one sample per bit refused");
	const u8 seven[] = { FJ_USB_K, FJ_USB_J, FJ_USB_K, FJ_USB_J, FJ_USB_K, FJ_USB_J, FJ_USB_K, FJ_USB_K,
			     FJ_USB_K, FJ_USB_K, FJ_USB_K, FJ_USB_K, FJ_USB_K, FJ_USB_K, FJ_USB_K, FJ_USB_SE0 };
	CHECK(fj_usb_packet(out, sizeof(out), seven, sizeof(seven), 0) == FJ_USB_ESTUFF, "seven equal bits");
	const u8 badsync[] = { FJ_USB_K, FJ_USB_K, FJ_USB_SE0 };
	CHECK(fj_usb_packet(out, sizeof(out), badsync, sizeof(badsync), 0) == FJ_USB_EFRAME, "bad sync");
	u8 pkt[FJ_USB_PACKET_MAX], big[256];
	u8 payload[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
	size_t len = fj_usb_data(pkt, FJ_USB_PID_DATA0, payload, 8);
	n = fj_usb_states_packet(big, sizeof(big), 0, pkt, len, 1);
	CHECK(fj_usb_packet(out, len - 1, big, n, 0) == FJ_USB_ESIZE, "output too small");
	CHECK(fj_usb_packet(out, sizeof(out), big, n, 0) == (int)len, "ideal states decode");
	big[n - 3] = big[n - 3] == FJ_USB_J ? FJ_USB_K : FJ_USB_J;
	int r = fj_usb_packet(out, sizeof(out), big, n, 0);
	CHECK(r < 0 || !fj_usb_crc16_ok(out + 1, (size_t)r - 1), "a flipped final cell is caught");
}

static void test_quiet_rule(void)
{
	struct fj_usb_quiet q = { 0 };
	u32 w[40];
	size_t i;

	for (i = 0; i < 40; i++)
		w[i] = (i < 20) ? 0x12345678u + (u32)i : 0x55555555u;
	CHECK(!fj_usb_quiet_step(&q, w, 10, 16), "changing words never end the capture");
	CHECK(!fj_usb_quiet_step(&q, w, 30, 16), "9 identical words are not enough");
	CHECK(fj_usb_quiet_step(&q, w, 40, 16) && q.seen == 37 && q.run == 16,
	      "the 17th identical word ends it (16 repeats), seen %zu run %u", q.seen, q.run);
	memset(&q, 0, sizeof(q));
	CHECK(!fj_usb_quiet_step(&q, w, 0, 16), "nothing captured yet");
	/* All-zero words from the start (no device): the first word has no predecessor. */
	memset(w, 0, sizeof(w));
	memset(&q, 0, sizeof(q));
	CHECK(fj_usb_quiet_step(&q, w, 40, 16) && q.seen == 17, "SE0 idle ends after 17 words, seen %zu", q.seen);
}

/* Map finding 6: no packet's samples may look idle for 16 words at the engine's rate. */
static void test_quiet_never_fires_inside_a_packet(void)
{
	static const u8 payloads[][8] = {
		{ 0 }, { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff },
		{ 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55 },
		{ 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa },
		{ 0x7f, 0x7f, 0x7f, 0x7f, 0x7f, 0x7f, 0x7f, 0x7f },
	};
	struct fj_usb_timing t;
	u8 pkt[FJ_USB_PACKET_MAX], st[256];
	u32 words[64];
	size_t i, k;

	CHECK(fj_usb_timing(324000000, &t), "timing");
	for (i = 0; i < sizeof(payloads) / sizeof(payloads[0]); i++) {
		size_t len = fj_usb_data(pkt, FJ_USB_PID_DATA0, payloads[i], 8);
		size_t n = fj_usb_states_packet(st, sizeof(st), 0, pkt, len, 1), nw = 0, s = 0;
		struct fj_usb_quiet q = { 0 };
		bool fired = false;

		/* Ideal sampling: each state exactly samples_per_bit times, 16 per word. */
		memset(words, 0, sizeof(words));
		for (k = 0; k < n * t.samples_per_bit && nw < 64; k++) {
			words[nw] |= (u32)st[k / t.samples_per_bit] << (2 * s);
			if (++s == 16) {
				s = 0;
				nw++;
			}
		}
		for (k = 1; k <= nw && !fired; k++)
			fired = fj_usb_quiet_step(&q, words, k, 16);
		CHECK(!fired, "payload %zu: quiet rule fired inside the packet (%zu words)", i, nw);
	}
}

static void test_pre(void)
{
	u8 states[64], pkt[3];
	size_t n = fj_usb_states_pre(states, sizeof(states), 0), i, se0 = 0;

	/* sync (8) + PID PRE (8, no stuffing in 0x3c) + 4 released, and no EOP anywhere. */
	CHECK(n == 20, "PRE is 20 states, got %zu", n);
	for (i = 0; i < n; i++)
		se0 += states[i] == FJ_USB_SE0;
	CHECK(se0 == 0, "PRE has no SE0");
	CHECK(states[16] == FJ_USB_J && states[19] == FJ_USB_J, "the gap is driven idle");
	CHECK(states[0] == FJ_USB_K && states[7] == FJ_USB_K, "sync starts with K and ends KK");
	/* A low-speed IN token after it: every bit eight states wide, EOP of 16. */
	fj_usb_token(pkt, FJ_USB_PID_IN, 2, 1);
	n = fj_usb_states_packet(states, sizeof(states), n, pkt, 3, FJ_USB_LS_REPEAT);
	CHECK(n == 0, "64 states cannot hold a x8 token (%zu)", n);
	{
		static u8 big[600];
		size_t m = fj_usb_states_pre(big, sizeof(big), 0);

		m = fj_usb_states_packet(big, sizeof(big), m, pkt, 3, FJ_USB_LS_REPEAT);
		CHECK(m > 20 + 8 * 32 && big[m - 1] == FJ_USB_SE0 && big[m - 16] == FJ_USB_SE0 && big[m - 17] != FJ_USB_SE0,
		      "x8 token ends with a 16-state EOP (%zu states)", m);
		for (i = 20; i + 8 <= m; i += 8) {
			bool same = true;
			size_t k;

			for (k = 1; k < 8; k++)
				same = same && big[i + k] == big[i];
			CHECK(same, "state %zu: eight identical", i);
			if (!same)
				break;
		}
	}
}

/*
 * The recovery loop as it was before its whole-word fast paths, sample by sample: the oracle the fast
 * paths must equal on every capture.
 */
static size_t recover_ref(u8 *states, size_t max, const u32 *words, size_t nwords, unsigned int samples_per_bit)
{
	const int half = (int)samples_per_bit / 2;
	size_t n = 0, held_from = 0;
	unsigned int last = FJ_USB_J, se0_run = 0;
	bool started = false;
	int phase = 0;

	if (samples_per_bit < 2)
		return 0;
	for (size_t w = 0; w < nwords; w++) {
		for (unsigned int k = 0; k < 16; k++) {
			unsigned int s = (words[w] >> (2 * k)) & 3;

			if (s == FJ_USB_SE0) {
				if (!started)
					continue;
				if (se0_run++ == 0)
					held_from = n;
				if (se0_run < samples_per_bit) {
					if (--phase > 0)
						continue;
					if (n >= max)
						return n;
					states[n++] = (u8)last;
					phase = (int)samples_per_bit;
					continue;
				}
				n = held_from;
				if (n >= max)
					return n;
				states[n++] = FJ_USB_SE0;
				started = false;
				se0_run = 0;
				continue;
			}
			se0_run = 0;
			if (!started) {
				if (s != FJ_USB_K)
					continue;
				started = true;
				last = s;
				phase = half;
				continue;
			}
			if (s != last) {
				last = s;
				phase = half;
				continue;
			}
			if (--phase > 0)
				continue;
			if (n >= max)
				return n;
			states[n++] = (u8)s;
			phase = (int)samples_per_bit;
		}
	}
	return n;
}

/* Captures as a line gives them: runs of J, K and SE0 of any length, idle J before and after, any cell size and
 * any output bound; the fast paths must give the reference's states, count and truncation exactly. */
static void test_recover_equals_reference(void)
{
	static u32 words[320];
	static u8 a[1024], b[1024];
	unsigned int differ = 0;

	for (unsigned int trial = 0; trial < 20000; trial++) {
		unsigned int nw = 1 + next_random() % 320, spb = 2 + next_random() % 30, sample = 0;
		size_t max = next_random() % 3 ? sizeof(a) : next_random() % 64, na, nb;
		unsigned int state = FJ_USB_J, run = 0;

		for (unsigned int i = 0; i < nw; i++) {
			u32 word = 0;

			for (unsigned int k = 0; k < 16; k++, sample++) {
				if (!run) {
					unsigned int r = next_random() % 16;
					state = r < 9 ? (state == FJ_USB_J ? FJ_USB_K : FJ_USB_J) : r < 13 ? state : FJ_USB_SE0;
					run = 1 + next_random() % (next_random() % 4 ? 3 * spb : spb / 2 + 1);
					if (sample < 48 || i >= nw - 3)
						state = FJ_USB_J, run = 1 + next_random() % 40;
				}
				word |= (u32)state << (2 * k);
				run--;
			}
			words[i] = word;
		}
		memset(a, 0xee, sizeof(a));
		memset(b, 0xee, sizeof(b));
		na = fj_usb_recover(a, max, words, nw, spb);
		nb = recover_ref(b, max, words, nw, spb);
		if (na != nb || memcmp(a, b, sizeof(a)))
			differ++;
	}
	CHECK(differ == 0, "%u of 20000 captures recovered differently from the sample-by-sample loop", differ);
}

/*
 * The receiver's margin across seeds, not one draw. test_receiver_model's engine checks pass on the
 * default seed; over 200 seeds the model fails a few packets from devices whose clocks run slow - full speed from
 * the spec's own +2,500 ppm (0.29% of packets), low speed from +2,500 ppm (8 in 54,000) - and none at zero or
 * negative error. The rates are this engine's, measured; the guard holds them from growing. The run meters, which
 * lock to every edge in the PIO, bring them to zero (below).
 */
static bool exchange_runs(double clk_hz, const struct link *l, const u8 *reply, size_t reply_len,
			  double jitter, int *why);

static void test_receiver_margin_across_seeds(void)
{
	static const double ppm[] = { -15000, -5000, -2500, 0, 2500, 5000, 15000 };
	static const u8 glitch[] = { FJ_USB_SE0, 3 };
	const double fs_bit = 1.0 / 12e6, ls_bit = 1.0 / 1.5e6, fs_x = 1.5e-9, ls_x = 30e-9;
	unsigned fail[2][7] = {{0}}, tot[2][7] = {{0}};
	u32 saved = rng;
	struct fj_usb_timing t;

	CHECK(fj_usb_timing(324000000, &t), "324 MHz timing");
	struct receiver rx[2] = { { 324e6, t.samples_per_bit, t.rx_lead_delay, t.rx_sample_delay },
				  { 324e6 / 8, t.samples_per_bit, t.rx_lead_delay, t.rx_sample_delay } };
	for (unsigned seed = 0; seed < 50; seed++) {
		rng = 0x2545f491u + seed * 0x9e3779b9u;
		for (unsigned sp = 0; sp < 2; sp++)
			for (unsigned p = 0; p < 7; p++)
				for (unsigned g = 0; g < 3; g++)
					for (unsigned trial = 0; trial < 30; trial++) {
						struct link l = { .bit = sp ? ls_bit : fs_bit, .dev_ppm = ppm[p],
								  .with_token = !sp, .xover = g ? (sp ? ls_x : fs_x) : 0,
								  .glitch = g ? glitch[g - 1] : 0 };
						u8 reply[FJ_USB_PACKET_MAX];
						size_t len;
						int why;

						make_reply(reply, &len, trial);
						tot[sp][p]++;
						if (!exchange(&rx[sp], &l, reply, len, &why))
							fail[sp][p]++;
					}
	}
	rng = saved;
	for (unsigned sp = 0; sp < 2; sp++) {
		unsigned slow = 0, slow_tot = 0;

		printf("margin 324 MHz engine %s across 50 seeds:", sp ? "LS" : "FS");
		for (unsigned p = 0; p < 7; p++) {
			printf(" %+.0f:%u/%u", ppm[p], fail[sp][p], tot[sp][p]);
			if (ppm[p] <= 0)
				CHECK(!fail[sp][p], "%s at %+.0f ppm: %u packets failed", sp ? "LS" : "FS", ppm[p], fail[sp][p]);
			else
				slow += fail[sp][p], slow_tot += tot[sp][p];
		}
		printf("\n");
		/* the measured rates, with room: FS ~0.29%, LS ~0.01%; either growing is a regression */
		CHECK(slow * 1000 <= slow_tot * (sp ? 1u : 5u), "%s slow devices: %u of %u packets failed",
		      sp ? "LS" : "FS", slow, slow_tot);
	}
	/* the run meters over the same seeds: no clock offset fails, slow or fast */
	memset(fail, 0, sizeof(fail));
	memset(tot, 0, sizeof(tot));
	for (unsigned seed = 0; seed < 50; seed++) {
		rng = 0x2545f491u + seed * 0x9e3779b9u;
		for (unsigned sp = 0; sp < 2; sp++)
			for (unsigned p = 0; p < 7; p++)
				for (unsigned g = 0; g < 3; g++)
					for (unsigned trial = 0; trial < 30; trial++) {
						struct link l = { .bit = sp ? ls_bit : fs_bit, .dev_ppm = ppm[p],
								  .with_token = !sp, .xover = g ? (sp ? ls_x : fs_x) : 0,
								  .glitch = g ? glitch[g - 1] : 0 };
						u8 reply[FJ_USB_PACKET_MAX];
						size_t len;
						int why;

						make_reply(reply, &len, trial);
						tot[sp][p]++;
						if (!exchange_runs(324e6, &l, reply, len, 0, &why))
							fail[sp][p]++;
					}
	}
	rng = saved;
	for (unsigned sp = 0; sp < 2; sp++) {
		printf("margin 324 MHz run meters %s across 50 seeds:", sp ? "LS" : "FS");
		for (unsigned p = 0; p < 7; p++) {
			printf(" %+.0f:%u/%u", ppm[p], fail[sp][p], tot[sp][p]);
			CHECK(!fail[sp][p], "run meters %s at %+.0f ppm: %u packets failed", sp ? "LS" : "FS", ppm[p],
			      fail[sp][p]);
		}
		printf("\n");
	}
}

/*
 * fj_usb_stream() is what the driver encoded on every poll, so its streams can be encoded once. The
 * oracle is the composition it replaces, kept here verbatim: the token's (states_one(0, ...) then fj_usb_pack) and
 * the ACK's (ack_arm's lead of J, the PRE at low speed, the packet). Every address, endpoint, token PID and speed.
 */
static size_t stream_ref(u32 *words, size_t max_words, size_t lead, const u8 *pkt, size_t len, bool ls)
{
	static u8 st[2048];
	size_t n = lead;

	memset(st, FJ_USB_J, n);
	if (ls)
		n = fj_usb_states_pre(st, sizeof(st), n);
	n = fj_usb_states_packet(st, sizeof(st), n, pkt, len, ls ? FJ_USB_LS_REPEAT : 1u);
	return n ? fj_usb_pack(words, max_words, st, n) : 0;
}

static void test_stream_is_the_encoding_it_replaces(void)
{
	static const u8 pids[] = { FJ_USB_PID_IN, FJ_USB_PID_OUT, FJ_USB_PID_SETUP };
	static u8 scratch[2048];
	u32 a[64], b[64];
	unsigned int bad = 0, total = 0;
	size_t n, wa, wb;

	for (unsigned int p = 0; p < sizeof(pids); p++)
		for (unsigned int addr = 0; addr < 128; addr++)
			for (unsigned int ep = 0; ep < 16; ep++)
				for (int ls = 0; ls < 2; ls++) {
					u8 tok[3];

					fj_usb_token(tok, pids[p], (u8)addr, (u8)ep);
					memset(a, 0x5a, sizeof(a));
					memset(b, 0xa5, sizeof(b));
					wa = fj_usb_stream(a, 64, scratch, sizeof(scratch), 0, tok, 3, ls, &n);
					wb = stream_ref(b, 64, 0, tok, 3, ls);
					total++;
					if (!wa || wa != wb || memcmp(a, b, wa * sizeof(u32)))
						bad++;
				}
	CHECK(!bad, "token streams: %u of %u differ from the per-poll encoding", bad, total);

	for (int ls = 0; ls < 2; ls++) {
		u8 ack = fj_usb_pid_byte(FJ_USB_PID_ACK);
		size_t lead = ls ? FJ_USB_LS_REPEAT + 12u : 3u;

		wa = fj_usb_stream(a, 32, scratch, sizeof(scratch), lead, &ack, 1, ls, &n);
		wb = stream_ref(b, 32, lead, &ack, 1, ls);
		CHECK(wa && wa == wb && !memcmp(a, b, wa * sizeof(u32)), "the %s ACK's stream differs",
		      ls ? "low-speed" : "full-speed");
	}
	/* the driver's room: a low-speed token with its PRE fits the memo's 48 words, the ACK the 32 of ack_words */
	{
		u8 tok[3];

		fj_usb_token(tok, FJ_USB_PID_IN, 127, 15);
		CHECK(fj_usb_stream(a, 48, scratch, sizeof(scratch), 0, tok, 3, true, &n) != 0, "a LS token exceeds 48 words");
	}
	/* too small a scratch or word buffer is refused, not overrun */
	{
		u8 tok[3];

		fj_usb_token(tok, FJ_USB_PID_IN, 1, 1);
		CHECK(fj_usb_stream(a, 64, scratch, 40, 0, tok, 3, true, &n) == 0, "a short scratch was overrun");
		CHECK(fj_usb_stream(a, 4, scratch, sizeof(scratch), 0, tok, 3, true, &n) == 0, "a short word buffer was overrun");
	}
}

/* ---- the run meters (fj_usb_from_runs) ---- */

/*
 * The eight words over the waveform, cycle by cycle, for one line (0 D+, 1 D-: the model's state bits), starting in
 * the loop its idle level picks; each push is x's low byte (in x, 8; autopush at 8):
 *   0 H_s: jmp x-- H_c   1 H_c: jmp pin H_s   2 in x, 8   3 mov x, ~null
 *   4 L_c: jmp pin L_e   5 jmp x-- L_c        6 L_e: in x, 8   7 mov x, ~null (wrap to 1)
 * @jitter: each pin read sees the line up to that many seconds late or early (a crude analogue spread). @width: the
 * field's bytes (in x, 8 or in x, 16), little-endian. Returns the fields pushed.
 */
static size_t run_meter(unsigned int line, double clk_hz, double t_end, u8 *out, size_t max, double jitter,
			unsigned int width)
{
	const double tc = 1.0 / clk_hz;
	size_t seg = 0, n = 0;
	unsigned int pc = (wave[0].state >> line) & 1 ? 1 : 4;
	u32 x = 0xffffffffu;

	for (double c = 0; c * tc < t_end && (n + 1) * width <= max; c++) {
		double t = c * tc + (jitter ? (unit_random() - 0.5) * 2 * jitter : 0);
		int pin;

		while (seg + 1 < nwave && wave[seg + 1].t <= t)
			seg++;
		while (seg && wave[seg].t > t)
			seg--;
		pin = (wave[seg].state >> line) & 1;
		switch (pc) {
		case 0: x--; pc = 1; break;
		case 1: pc = pin ? 0 : 2; break;
		case 2: out[n * width] = (u8)x; if (width == 2) out[n * width + 1] = (u8)(x >> 8); n++; pc = 3; break;
		case 3: x = 0xffffffffu; pc = 4; break;
		case 4: pc = pin ? 6 : 5; break;
		case 5: x--; pc = 4; break;
		case 6: out[n * width] = (u8)x; if (width == 2) out[n * width + 1] = (u8)(x >> 8); n++; pc = 7; break;
		default: x = 0xffffffffu; pc = 1; break;
		}
	}
	return n;
}

/* exchange()'s capture through the run meters at @clk_hz (324 MHz at full speed, 324/8 at low) */
static bool exchange_runs(double clk_hz, const struct link *l, const u8 *reply, size_t reply_len, double jitter,
			  int *why)
{
	u8 tok[3], st[8 * FJ_USB_PACKET_STATES(FJ_USB_PACKET_MAX)], got[16], dp[2048], dm[2048];
	static u8 states[4096];
	size_t n, np, nm, ns;
	double t = (3.0 + unit_random()) * l->bit;
	unsigned int index = 0, width;
	int len;

	nwave = 0;
	wave_add(0, FJ_USB_J);
	fj_usb_token(tok, FJ_USB_PID_IN, 2, 1);
	if (l->with_token) {
		n = fj_usb_states_packet(st, sizeof(st), 0, tok, 3, 1);
		t = wave_states(t, st, n, l->bit, 0, 0);
		wave_add(t, FJ_USB_J);
		t += (2.0 + 4.5 * unit_random()) * l->bit;
		index = 1;
	}
	n = fj_usb_states_packet(st, sizeof(st), 0, reply, reply_len, 1);
	t = wave_states(t, st, n, l->bit * (1.0 + l->dev_ppm * 1e-6), l->xover, l->glitch);
	wave_add(t, FJ_USB_J);
	t += 12 * l->bit;
	/* a field a byte while a cell is 27 cycles; at low speed and divider 1 (216 cycles a cell) two */
	width = clk_hz * l->bit > 100 ? 2 : 1;
	np = run_meter(0, clk_hz, t, dp, sizeof(dp), jitter, width);
	nm = run_meter(1, clk_hz, t, dm, sizeof(dm), jitter, width);
	ns = fj_usb_from_runs(states, sizeof(states), dp, np, dm, nm, false, (unsigned int)(clk_hz * l->bit + 0.5), width,
			      index + 1);	/* as rx_packet asks: stop after the reply */
	*why = 0;
	if (l->with_token) {
		len = fj_usb_packet(got, sizeof(got), states, ns, 0);
		if (len != 3 || memcmp(got, tok, 3)) {
			*why = len < 0 ? len : -10;
			return false;
		}
	}
	len = fj_usb_packet(got, sizeof(got), states, ns, index);
	if (len != (int)reply_len || memcmp(got, reply, reply_len)) {
		*why = len < 0 ? len : -11;
		return false;
	}
	return true;
}

static unsigned run_sweep(double clk_hz, double bit, double xover, bool with_token, double jitter, unsigned *total,
			  int *first_why)
{
	static const double ppm[] = { -15000, -5000, -2500, 0, 2500, 5000, 15000 };
	static const u8 glitch[] = { FJ_USB_SE0, 3 };
	unsigned pass = 0;

	*total = 0;
	*first_why = 0;
	for (size_t p = 0; p < sizeof(ppm) / sizeof(ppm[0]); p++)
		for (unsigned g = 0; g < 3; g++)
			for (unsigned trial = 0; trial < 30; trial++) {
				struct link l = {
					.bit = bit, .dev_ppm = ppm[p], .with_token = with_token,
					.xover = g ? xover : 0, .glitch = g ? glitch[g - 1] : 0,
				};
				u8 reply[FJ_USB_PACKET_MAX];
				size_t len;
				int why;

				make_reply(reply, &len, trial);
				(*total)++;
				if (exchange_runs(clk_hz, &l, reply, len, jitter, &why))
					pass++;
				else if (!*first_why)
					*first_why = why;
			}
	return pass;
}

/*
 * The run meters decode every reply the sampler's sweep sends - device clocks to +/-1.5%, crossover
 * glitches of SE0 and SE1, our token first at full speed - at both speeds, and with each pin read up to a
 * quarter cell's jitter (the sampler's recovery fails from +2,500 ppm at full speed)
 */
static void test_run_receiver_model(void)
{
	const double fs_bit = 1.0 / 12e6, ls_bit = 1.0 / 1.5e6, fs_x = 1.5e-9, ls_x = 30e-9;
	unsigned total, pass;
	int why;

	pass = run_sweep(324e6, fs_bit, fs_x, true, 0, &total, &why);
	printf("runs   324 MHz FS: %u/%u\n", pass, total);
	CHECK(pass == total, "run meters at full speed (first error %d)", why);
	pass = run_sweep(324e6, ls_bit, ls_x, false, 0, &total, &why);
	printf("runs   324 MHz LS, divider 1, 16-bit fields: %u/%u\n", pass, total);
	CHECK(pass == total, "run meters at low speed (first error %d)", why);
	pass = run_sweep(324e6, fs_bit, fs_x, true, 15e-9, &total, &why);
	printf("runs   324 MHz FS, reads +/-15 ns: %u/%u\n", pass, total);
	CHECK(pass == total, "run meters with jitter (first error %d)", why);
}

/* the low-speed swap: D- idles high, so its machine starts high and D+'s low - the same stream, lines exchanged */
static void test_run_lines_swap(void)
{
	u8 st[8 * FJ_USB_PACKET_STATES(FJ_USB_PACKET_MAX)], dp[512], dm[512], got[16], pkt[16];
	static u8 states[2048];
	size_t n, np, nm, ns, len = fj_usb_data(pkt, FJ_USB_PID_DATA1, (const u8 *)"\x00\xff\x3f\xfe", 4);
	const double bit = 1.0 / 1.5e6, clk = 324e6 / 8;
	int r;

	nwave = 0;
	wave_add(0, FJ_USB_J);
	n = fj_usb_states_packet(st, sizeof(st), 0, pkt, len, 1);
	wave_add(wave_states(4 * bit, st, n, bit, 0, 0), FJ_USB_J);
	np = run_meter(1, clk, (4 + n + 12) * bit, dp, sizeof(dp), 0, 1);	/* D+ at low speed is the model's D- */
	nm = run_meter(0, clk, (4 + n + 12) * bit, dm, sizeof(dm), 0, 1);
	ns = fj_usb_from_runs(states, sizeof(states), dp, np, dm, nm, true, 27, 1, 0);
	r = fj_usb_packet(got, sizeof(got), states, ns, 0);
	CHECK(r == (int)len && !memcmp(got, pkt, len), "low speed: D- idles high (got %d)", r);
	CHECK(fj_usb_from_runs(states, sizeof(states), dp, 0, dm, nm, true, 27, 1, 0) == 0, "no runs, no states");
	CHECK(fj_usb_from_runs(states, sizeof(states), dp, np, dm, nm, true, 27, 3, 0) == 0, "a field 1 or 2 bytes");
}

/*
 * Low speed behind the hub, as the host captures it: our PRE at full speed, our token at low speed (each state eight
 * times at the full-speed clock, the TX stream's x8), then the device's reply at its own low-speed clock - all in
 * full-speed polarity, J on D+, as a hub repeats low speed upstream. Decoded at the low-speed cell (divider 1: 216
 * cycles), the PRE is a fragment without an end that runs into our token, which still ends at its own EOP - so the
 * reply is packet 1, as rx_packet asks for it.
 */
static void test_run_low_speed_with_pre(void)
{
	static u8 st[8 * FJ_USB_PACKET_STATES(FJ_USB_PACKET_MAX)], dp[4096], dm[4096], states[4096];
	const double fs_bit = 1.0 / 12e6, ls_bit = 1.0 / 1.5e6;
	unsigned pass = 0, total = 0;

	for (unsigned trial = 0; trial < 60; trial++) {
		static const double ppm[] = { -5000, 0, 5000 };
		u8 tok[3], reply[FJ_USB_PACKET_MAX], got[16];
		size_t n, len, np, nm, ns;
		double t;
		int r;

		make_reply(reply, &len, trial);
		fj_usb_token(tok, FJ_USB_PID_IN, 3, 1);
		nwave = 0;
		wave_add(0, FJ_USB_J);
		n = fj_usb_states_pre(st, sizeof(st), 0);
		n = fj_usb_states_packet(st, sizeof(st), n, tok, 3, FJ_USB_LS_REPEAT);
		t = wave_states((3.0 + unit_random()) * fs_bit, st, n, fs_bit, 0, 0);
		wave_add(t, FJ_USB_J);
		t += (2.0 + 4.5 * unit_random()) * ls_bit;
		n = fj_usb_states_packet(st, sizeof(st), 0, reply, len, 1);
		t = wave_states(t, st, n, ls_bit * (1.0 + ppm[trial % 3] * 1e-6), 30e-9, trial & 1 ? 3 : FJ_USB_SE0);
		wave_add(t, FJ_USB_J);
		t += 12 * ls_bit;
		np = run_meter(0, 324e6, t, dp, sizeof(dp), 0, 2);
		nm = run_meter(1, 324e6, t, dm, sizeof(dm), 0, 2);
		ns = fj_usb_from_runs(states, sizeof(states), dp, np, dm, nm, false, 216, 2, trial & 1 ? 2 : 0);
		r = fj_usb_packet(got, sizeof(got), states, ns, 1);
		total++;
		pass += r == (int)len && !memcmp(got, reply, len);
	}
	printf("runs   324 MHz LS behind the hub, our PRE and token in the capture: %u/%u\n", pass, total);
	CHECK(pass == total, "low speed with our PRE first: the reply is packet 1");
}


/* the run meters' end rule (rx_wait): a simulated clock, the stamp read only when a look sees a change */
static s64 sim_ns;
static unsigned int clock_reads;

static s64 sim_clock(void)
{
	clock_reads++;
	return sim_ns;
}

static void test_runs_quiet(void)
{
	const s64 quiet = 667;			/* full speed's quiet cells, about 8 bit times */
	struct fj_usb_runs_quiet q;
	s64 before;

	sim_ns = 1000;
	fj_usb_runs_quiet_start(&q, sim_ns);
	CHECK(!fj_usb_runs_quiet_step(&q, sim_ns, 0, true, sim_clock, quiet), "our stream going: never quiet");
	sim_ns += 2000;
	CHECK(!fj_usb_runs_quiet_step(&q, sim_ns, 0, true, sim_clock, quiet), "...however long it goes");
	sim_ns += 100;
	CHECK(!fj_usb_runs_quiet_step(&q, sim_ns, 0, false, sim_clock, quiet),
	      "our stream out: quiet since the last look that saw it (3,000 ns)");
	sim_ns += 500;
	CHECK(!fj_usb_runs_quiet_step(&q, sim_ns, 0, false, sim_clock, quiet), "600 ns since: not yet");
	sim_ns += 100;
	CHECK(!fj_usb_runs_quiet_step(&q, sim_ns, 5, false, sim_clock, quiet), "a reply's runs: the quiet starts again");
	sim_ns += 700;
	clock_reads = 0;
	CHECK(fj_usb_runs_quiet_step(&q, sim_ns, 5, false, sim_clock, quiet) && clock_reads == 0,
	      "700 ns with nothing new: the capture ends, and a quiet look reads no clock");

	/*
	 * An NMI's race: a look reads the clock at 100, a 2,000 ns interrupt lands before it reads the
	 * runs, and it finds our stream still going; our stream ends at once, and the device's reply - after its
	 * turnaround - is not in yet at the next look, 50 ns on. Stamped after the look, that is 50 ns of quiet; stamped
	 * with the clock before it, 2,050, and the capture would end before the reply: a silence.
	 */
	sim_ns = 0;
	fj_usb_runs_quiet_start(&q, sim_ns);
	before = 100;
	sim_ns = before + 2000;
	CHECK(!fj_usb_runs_quiet_step(&q, before, 3, true, sim_clock, quiet), "our stream seen going after the interrupt");
	CHECK(q.moved == 2100, "...stamped after the look (%lld), not before it", (long long)q.moved);
	sim_ns += 50;
	CHECK(!fj_usb_runs_quiet_step(&q, sim_ns, 3, false, sim_clock, quiet),
	      "the next look, before the reply: not quiet - the capture waits for it");
	CHECK(sim_ns - before >= quiet, "...where a stamp from before the interrupt would have ended it");
	sim_ns += 300;
	CHECK(!fj_usb_runs_quiet_step(&q, sim_ns, 9, false, sim_clock, quiet), "the reply's runs arrive");
	sim_ns += 700;
	CHECK(fj_usb_runs_quiet_step(&q, sim_ns, 9, false, sim_clock, quiet), "and its trailing quiet ends the capture");
}

int main(void)
{
	test_pre();
	test_vectors();
	test_line_vectors();
	test_states_bounds();
	test_pack();
	test_timing();
	test_recover_edges();
	test_quiet_rule();
	test_quiet_never_fires_inside_a_packet();
	test_runs_quiet();
	test_receiver_model();
	test_run_receiver_model();
	test_run_lines_swap();
	test_run_low_speed_with_pre();
	test_receiver_margin_across_seeds();
	test_recover_equals_reference();
	test_stream_is_the_encoding_it_replaces();
	printf("test_wire: %u checks, %u failures\n", checks, failures);
	return failures ? 1 : 0;
}
