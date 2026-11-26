// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* Fruit Jam USB wire engine (fruitjam_usb_wire.h). */
#define pr_fmt(fmt) "fruitjam-usb: " fmt

#include "fruitjam_usb_wire.h"
#ifdef __KERNEL__
#include <linux/string.h>
#else
#include <string.h>
#endif

static u8 fj_usb_crc5(u16 data, unsigned int bits)
{
	u8 crc = 0x1f;

	for (unsigned int i = 0; i < bits; i++)
		crc = ((crc ^ (data >> i)) & 1) ? (u8)((crc >> 1) ^ 0x14) : (u8)(crc >> 1);
	return (u8)(~crc & 0x1f);	/* transmit order, bit 0 first */
}

/* Bit-serial: on this board it measured faster than a table for HID-sized packets. */
static u16 fj_usb_crc16_run(const u8 *data, size_t len)
{
	u16 crc = 0xffff;

	while (len--) {
		crc ^= *data++;
		for (unsigned int i = 0; i < 8; i++)
			crc = (crc & 1) ? (u16)((crc >> 1) ^ 0xa001) : (u16)(crc >> 1);
	}
	return crc;
}

u16 fj_usb_crc16(const u8 *data, size_t len)
{
	return (u16)~fj_usb_crc16_run(data, len);
}

bool fj_usb_crc16_ok(const u8 *data_with_crc, size_t len)
{
	return len >= 2 && fj_usb_crc16_run(data_with_crc, len) == FJ_USB_CRC16_RESIDUAL;
}

static size_t fj_usb_token11(u8 *out, u8 pid, u16 field)
{
	field &= 0x7ff;
	out[0] = fj_usb_pid_byte(pid);
	out[1] = (u8)field;
	out[2] = (u8)((field >> 8) | (fj_usb_crc5(field, 11) << 3));
	return 3;
}

size_t fj_usb_token(u8 *out, u8 pid, u8 addr, u8 ep)
{
	return fj_usb_token11(out, pid, (u16)((addr & 0x7f) | ((ep & 0x0f) << 7)));
}

size_t fj_usb_sof(u8 *out, u16 frame)
{
	return fj_usb_token11(out, FJ_USB_PID_SOF, frame);
}

size_t fj_usb_data(u8 *out, u8 pid, const u8 *payload, size_t len)
{
	u16 crc = fj_usb_crc16(payload, len);

	out[0] = fj_usb_pid_byte(pid);
	for (size_t i = 0; i < len; i++)
		out[1 + i] = payload[i];
	out[1 + len] = (u8)crc;
	out[2 + len] = (u8)(crc >> 8);
	return len + 3;
}

size_t fj_usb_setup(u8 *out8, u8 type, u8 request, u16 value, u16 index,
		    u16 length)
{
	out8[0] = type;
	out8[1] = request;
	out8[2] = (u8)value;
	out8[3] = (u8)(value >> 8);
	out8[4] = (u8)index;
	out8[5] = (u8)(index >> 8);
	out8[6] = (u8)length;
	out8[7] = (u8)(length >> 8);
	return 8;
}

struct fj_usb_out {
	u8 *states;
	size_t max, n;
	bool overflow;
};

static void fj_usb_put(struct fj_usb_out *o, u8 s, unsigned int repeat)
{
	if (o->overflow || o->max - o->n < repeat) {
		o->overflow = true;
		return;
	}
	while (repeat--)
		o->states[o->n++] = s;
}

static size_t states_encode(struct fj_usb_out *o, const u8 *pkt, size_t len, unsigned int repeat, bool eop);

size_t fj_usb_states_packet(u8 *states, size_t max, size_t n, const u8 *pkt,
			    size_t len, unsigned int repeat)
{
	struct fj_usb_out o = { states, max, n, n > max };

	return states_encode(&o, pkt, len, repeat, true);
}

size_t fj_usb_states_pre(u8 *states, size_t max, size_t n)
{
	struct fj_usb_out o = { states, max, n, n > max };
	const u8 pre = fj_usb_pid_byte(FJ_USB_PID_PRE);

	if (!states_encode(&o, &pre, 1, 1, false))
		return 0;
	fj_usb_put(&o, FJ_USB_J, FJ_USB_PRE_GAP_BITS);
	return o.overflow ? 0 : o.n;
}

/* Sync, then the bytes LSB first with NRZI and bit stuffing, then (optionally) the EOP. */
static size_t states_encode(struct fj_usb_out *op, const u8 *pkt, size_t len, unsigned int repeat, bool eop)
{
	struct fj_usb_out o = *op;
	bool j = true;
	unsigned int ones = 0;

	for (size_t i = 0; i <= len; i++) {
		u8 byte = i ? pkt[i - 1] : 0x80;	/* sync first */

		for (unsigned int b = 0; b < 8; b++) {
			if ((byte >> b) & 1) {
				fj_usb_put(&o, j ? FJ_USB_J : FJ_USB_K, repeat);
				if (++ones < 6)
					continue;
			}
			/* A zero, or the stuffed transition after six ones. */
			j = !j;
			ones = 0;
			fj_usb_put(&o, j ? FJ_USB_J : FJ_USB_K, repeat);
		}
	}
	if (eop)
		fj_usb_put(&o, FJ_USB_SE0, 2 * repeat);
	*op = o;
	return o.overflow ? 0 : o.n;
}

size_t fj_usb_states_idle(u8 *states, size_t max, size_t n, unsigned int bits)
{
	struct fj_usb_out o = { states, max, n, n > max };

	fj_usb_put(&o, FJ_USB_RELEASED, bits);
	return o.overflow ? 0 : o.n;
}

size_t fj_usb_pack(u32 *words, size_t max_words, const u8 *states, size_t n)
{
	size_t nwords = (n + 1 + 7) / 8;	/* + the trailing release */

	if (nwords > max_words)
		return 0;
	for (size_t w = 0; w < nwords; w++)
		words[w] = 0;
	for (size_t i = 0; i < n; i++) {
		u32 entry = states[i] == FJ_USB_RELEASED ? 0 : 3u | ((u32)states[i] << 2);

		words[i / 8] |= entry << ((i % 8) * 4);
	}
	return nwords;
}

size_t fj_usb_stream(u32 *words, size_t max_words, u8 *states, size_t states_max, size_t lead,
		     const u8 *pkt, size_t len, bool ls, size_t *n_states)
{
	size_t n = lead;

	if (n > states_max)
		return 0;
	memset(states, FJ_USB_J, n);
	if (ls) {
		n = fj_usb_states_pre(states, states_max, n);
		if (!n)
			return 0;
	}
	n = fj_usb_states_packet(states, states_max, n, pkt, len, ls ? FJ_USB_LS_REPEAT : 1u);
	if (!n)
		return 0;
	*n_states = n;
	return fj_usb_pack(words, max_words, states, n);
}

bool fj_usb_timing(u32 sys_hz, struct fj_usb_timing *t)
{
	u32 cpb = sys_hz / 12000000u;
	unsigned int spb, cycles, lead;

	if (sys_hz % 12000000u || cpb < 2 || cpb > 32)
		return false;	/* out pins,2 [cpb - 2] needs a 5-bit delay */
	spb = cpb % 4 == 0 ? 4 : cpb % 3 == 0 ? 3 : 0;
	if (!spb)
		return false;
	cycles = cpb / spb;
	/*
	 * Centre the first sample in its slot: `wait` sees the start edge,
	 * `nop [lead]` runs one cycle later for lead + 1 cycles, and the first
	 * `in` samples lead + 2 cycles after the edge.
	 */
	lead = (cycles / 2 + cycles - 2) % cycles;
	t->cycles_per_bit = (u8)cpb;
	t->samples_per_bit = (u8)spb;
	t->tx_delay = (u8)(cpb - 2);
	t->rx_lead_delay = (u8)lead;
	t->rx_sample_delay = (u8)(cycles - 1);
	return true;
}

size_t fj_usb_recover(u8 *states, size_t max, const u32 *words,
		      size_t nwords, unsigned int samples_per_bit)
{
	const int half = (int)samples_per_bit / 2;
	size_t n = 0, held_from = 0;
	unsigned int last = FJ_USB_J, se0_run = 0;
	bool started = false;
	int phase = 0;

	if (samples_per_bit < 2)
		return 0;
	for (size_t w = 0; w < nwords; w++) {
		u32 word = words[w];

		/*
		 * Whole words where nothing can happen, sixteen samples at a step (a profile once found this
		 * loop at a sixth of the CPU's time awake). Before a packet, a word with no K: every
		 * sample of it is skipped. Inside one, a word of the state held: it only runs the cell clock
		 * down, a cell emitted each time the clock expires, exactly as sample by sample below.
		 */
		if (!started && !(word & (~word << 1) & 0xaaaaaaaau))
			continue;
		if (started && word == (last == FJ_USB_K ? 0xaaaaaaaau : 0x55555555u)) {
			unsigned int left = 16;

			se0_run = 0;
			while ((unsigned int)phase <= left) {
				left -= (unsigned int)phase;
				if (n >= max)
					return n;
				states[n++] = (u8)last;
				phase = (int)samples_per_bit;
			}
			phase -= (int)left;
			continue;
		}
		for (unsigned int k = 0; k < 16; k++) {
			unsigned int s = (word >> (2 * k)) & 3;

			if (s == FJ_USB_SE0) {
				if (!started)
					continue;
				if (se0_run++ == 0)
					held_from = n;
				if (se0_run < samples_per_bit) {
					/*
					 * Shorter than a bit: the J/K crossover,
					 * not an end. Hold the last state and keep
					 * the cell clock running.
					 */
					if (--phase > 0)
						continue;
					if (n >= max)
						return n;
					states[n++] = (u8)last;
					phase = (int)samples_per_bit;
					continue;
				}
				/*
				 * A full bit of SE0 ends the packet. Cells held
				 * inside this run were EOP, not data: drop them,
				 * so a packet decodes to whole bytes.
				 */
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
				/* A packet opens with K; its middle is half a bit away. */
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

/*
 * The cells of a J or K run: its cycles over a cell's, rounded; returns the states written. Forced inline, and the
 * count returned rather than written through a pointer: the kernel builds for size, and a pointer to the count put it
 * in memory and the function under the stack protector (the board measured some 140 cycles a run).
 */
static __always_inline size_t runs_emit(u8 *states, size_t max, size_t n, unsigned int state, u32 cycles, u32 cell)
{
	size_t cells = (2 * cycles + cell) / (2 * cell);

	if (cells > max - n)
		cells = max - n;
	memset(states + n, (int)state, cells);
	return n + cells;
}

/*
 * From each line's runs to its edges on the machines' own clock: a run of count c took 2c + 3 cycles from the edge
 * before it (two a count, then the push, the reload and the other loop's first read), so a read quantizes an edge by
 * two cycles and no error is carried. Between the two lines' edges the line's state is known: a state held under half
 * a cell, or under a whole cell between J and K, is a crossing - the lines switching a few cycles apart - its time
 * split between the states before and after it; SE0 held longer ends a packet. Each J or K run is rounded to cells on
 * its own: no phase is carried, so the device's clock and the gap before the reply cannot drift it.
 */
/* a run's count from its field: all ones less it */
static __always_inline u32 run_count(const u8 *f, size_t i, unsigned int width)
{
	return width == 2 ? 0xffffu - ((u32)f[2 * i] | (u32)f[2 * i + 1] << 8) : 0xffu - f[i];
}

size_t fj_usb_from_runs(u8 *states, size_t max, const u8 *dp, size_t ndp, const u8 *dm, size_t ndm,
			bool low_speed, unsigned int cell, unsigned int width, unsigned int packets)
{
	const unsigned int idle_p = low_speed ? 0 : 1, idle_m = low_speed ? 1 : 0;
	const u32 half = cell / 2;
	u32 tp = 0, tm = 0, now = 0, cur_d = 0, pend_d = 0;
	size_t ip = 1, im = 1, n = 0;
	unsigned int lp = !idle_p, lm = !idle_m, cur = FJ_USB_K, pend = 0, ends = 0;
	bool open = true, pending = false;

	if (!ndp || !ndm || !cell || (width != 1 && width != 2))
		return 0;
	if (ip < ndp)
		tp = 2u * run_count(dp, ip, width) + 3u;
	if (im < ndm)
		tm = 2u * run_count(dm, im, width) + 3u;
	while (ip < ndp || im < ndm) {
		bool from_p = ip < ndp && (im >= ndm || tp <= tm);
		u32 t = from_p ? tp : tm, d;
		unsigned int s;

		s = lp == idle_p && lm == idle_m ? FJ_USB_J : lp != idle_p && lm != idle_m ? FJ_USB_K :
		    !lp && !lm ? FJ_USB_SE0 : 3;
		if (t > now) {
			d = t - now;
			now = t;
			if (s == FJ_USB_J || s == FJ_USB_K) {
				if (pending) {
					bool between = open && cur != s;

					if (pend_d < half || (between && pend_d < cell) || pend != FJ_USB_SE0) {
						cur_d += pend_d / 2;
						d += pend_d - pend_d / 2;
					} else {
						if (open) {
							n = runs_emit(states, max, n, cur, cur_d, cell);
							if (n < max)
								states[n++] = FJ_USB_SE0;
							if (packets && ++ends == packets)
								return n;	/* the packet asked for is out */
						}
						open = false;
					}
					pending = false;
					pend_d = 0;
				}
				if (!open) {
					if (s == FJ_USB_K) {		/* idle J until a packet's first K */
						open = true;
						cur = s;
						cur_d = d;
					}
				} else if (s == cur) {
					cur_d += d;
				} else {
					n = runs_emit(states, max, n, cur, cur_d, cell);
					cur = s;
					cur_d = d;
				}
			} else {
				pend = pending && pend != s && (pend == FJ_USB_SE0 || s == FJ_USB_SE0) ? FJ_USB_SE0 : s;
				pend_d += d;
				pending = true;
			}
		}
		if (from_p) {
			lp = !lp;
			if (++ip < ndp)
				tp += 2u * run_count(dp, ip, width) + 3u;
		} else {
			lm = !lm;
			if (++im < ndm)
				tm += 2u * run_count(dm, im, width) + 3u;
		}
	}
	if (pending && pend == FJ_USB_SE0 && pend_d >= half && open) {
		n = runs_emit(states, max, n, cur, cur_d, cell);
		if (n < max)
			states[n++] = FJ_USB_SE0;
	}
	return n;
}

int fj_usb_packet(u8 *out, size_t out_max, const u8 *states, size_t n,
		  unsigned int index)
{
	size_t i = 0, start, bits = 0, len = 0;
	unsigned int ones = 0, seen = 0;
	bool prev_j = true;
	u8 byte = 0;

	for (;; i++) {
		start = i;
		while (i < n && states[i] != FJ_USB_SE0)
			i++;
		if (i >= n)
			return FJ_USB_ENOPKT;	/* no end marker: not a whole packet */
		if (i > start && seen++ == index)
			break;
	}
	for (size_t k = start; k < i; k++) {
		bool j = states[k] != FJ_USB_K;

		if (j == prev_j) {
			if (++ones > 6)
				return FJ_USB_ESTUFF;
			byte |= (u8)(1u << (bits % 8));
		} else {
			prev_j = j;
			if (ones == 6) {
				ones = 0;
				continue;	/* stuffed */
			}
			ones = 0;
		}
		prev_j = j;
		if (++bits % 8)
			continue;
		if (bits == 8) {
			if (byte != 0x80)
				return FJ_USB_EFRAME;
		} else if (len < out_max) {
			out[len++] = byte;
		} else {
			return FJ_USB_ESIZE;
		}
		byte = 0;
	}
	if (bits % 8 || !len || !fj_usb_pid_ok(out[0]))
		return FJ_USB_EFRAME;
	return (int)len;
}

bool fj_usb_runs_quiet_step(struct fj_usb_runs_quiet *q, s64 before, u32 runs, bool own, s64 (*clock)(void),
			    s64 quiet_ns)
{
	if (own || runs != q->seen) {
		q->seen = runs;
		q->moved = clock();
		return false;
	}
	return before - q->moved >= quiet_ns;
}

bool fj_usb_quiet_step(struct fj_usb_quiet *q, const u32 *words, size_t now, unsigned int run)
{
	while (q->seen < now) {
		u32 w = words[q->seen++];

		if (q->seen > 1 && w == q->last)
			q->run++;
		else
			q->run = 0;
		q->last = w;
		if (q->run >= run)
			return true;
	}
	return false;
}
