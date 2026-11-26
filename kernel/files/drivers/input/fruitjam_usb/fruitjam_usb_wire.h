/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * Fruit Jam USB wire engine: packet math, line states, PIO stream packing and
 * oversampled receive recovery. Pure C with no hardware access, shared by the
 * kernel driver and the host tests. Distilled from an earlier PIO-USB host for
 * this chip.
 */
#ifndef FJ_USB_WIRE_H
#define FJ_USB_WIRE_H

#ifdef __KERNEL__
#include <linux/types.h>
#else
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef int64_t s64;
#endif

/*
 * Line states as PIO pin pairs, D+ in bit 0 and D- in bit 1. The link to the
 * CH334F is full speed, so J is D+ high for every packet on it, low-speed
 * packets included.
 */
#define FJ_USB_SE0		0
#define FJ_USB_J		1
#define FJ_USB_K		2
#define FJ_USB_RELEASED		4	/* transmit only: bus undriven for one bit */

#define FJ_USB_PID_OUT		0x1
#define FJ_USB_PID_ACK		0x2
#define FJ_USB_PID_DATA0	0x3
#define FJ_USB_PID_SOF		0x5
#define FJ_USB_PID_IN		0x9
#define FJ_USB_PID_NAK		0xa
#define FJ_USB_PID_DATA1	0xb
#define FJ_USB_PID_PRE		0xc
#define FJ_USB_PID_SETUP	0xd
#define FJ_USB_PID_STALL	0xe

#define FJ_USB_REQ_GET_STATUS		0x00
#define FJ_USB_REQ_CLEAR_FEATURE	0x01
#define FJ_USB_REQ_SET_FEATURE		0x03
#define FJ_USB_REQ_SET_ADDRESS		0x05
#define FJ_USB_REQ_GET_DESCRIPTOR	0x06
#define FJ_USB_REQ_SET_CONFIGURATION	0x09
#define FJ_USB_HID_REQ_SET_IDLE		0x0a
#define FJ_USB_HID_REQ_SET_PROTOCOL	0x0b

#define FJ_USB_CRC16_RESIDUAL	0xb001

/* Largest packet on this bus: PID + a 64-byte payload (the hub's ep0) + CRC16. */
#define FJ_USB_PACKET_MAX	67

/* Worst-case line states for a packet of @bytes (PID..CRC): sync, bit stuffing, EOP. */
#define FJ_USB_PACKET_STATES(bytes)	((8u * ((bytes) + 1u) * 7u) / 6u + 2u)

static inline u8 fj_usb_pid_byte(u8 pid)
{
	return (u8)((pid & 0x0f) | ((~pid & 0x0f) << 4));
}

static inline bool fj_usb_pid_ok(u8 byte)
{
	return ((byte ^ 0xf0) >> 4) == (byte & 0x0f);
}

u16 fj_usb_crc16(const u8 *data, size_t len);
bool fj_usb_crc16_ok(const u8 *data_with_crc, size_t len);

/* Packet builders write PID..CRC into @out and return the byte count. */
size_t fj_usb_token(u8 *out, u8 pid, u8 addr, u8 ep);
size_t fj_usb_sof(u8 *out, u16 frame);
size_t fj_usb_data(u8 *out, u8 pid, const u8 *payload, size_t len);
size_t fj_usb_setup(u8 *out8, u8 type, u8 request, u16 value, u16 index,
		    u16 length);

/*
 * Transmit states. Each appends to @states[@n..@max) and returns the new
 * count, or 0 if it does not fit (never a silent truncation). @repeat is 1
 * for full speed and 8 for a low-speed packet sent at the full-speed clock.
 */
size_t fj_usb_states_packet(u8 *states, size_t max, size_t n, const u8 *pkt,
			    size_t len, unsigned int repeat);
size_t fj_usb_states_idle(u8 *states, size_t max, size_t n, unsigned int bits);
/*
 * PRE for a low-speed packet behind the hub: sync + PID PRE at full speed with
 * no EOP, then FJ_USB_PRE_GAP_BITS bit times driven idle (J) for the hub to
 * enable its low-speed ports. Driven, not released: a released pair reads as
 * both-high on this board while D- decays through its pull-down, which the
 * hub may take for SE1. The packet that follows is built with repeat 8.
 */
#define FJ_USB_PRE_GAP_BITS	4u
#define FJ_USB_LS_REPEAT	8u
size_t fj_usb_states_pre(u8 *states, size_t max, size_t n);

/*
 * Pack states into transmit words: 4-bit entries (pindirs:2, pins:2), eight
 * per word, first entry in the low bits. A trailing release entry is always
 * added so the stream never leaves the bus driven. Returns words, or 0.
 */
size_t fj_usb_pack(u32 *words, size_t max_words, const u8 *states, size_t n);

/*
 * One packet's whole transmit stream, as the PIO takes it: @lead J states, then - for a low-speed device behind
 * the hub - the PRE, then the packet at its speed, packed into words (@states is the caller's scratch). The same
 * arguments give the same words, so a stream that never changes - an endpoint's IN token, the ACK - is encoded
 * once (encoding them on every poll was the driver's largest cost). Returns words, or 0;
 * *@n_states is the states packed.
 */
size_t fj_usb_stream(u32 *words, size_t max_words, u8 *states, size_t states_max, size_t lead,
		     const u8 *pkt, size_t len, bool ls, size_t *n_states);

/*
 * Receive timing from clk_sys. The bit period must be a whole number of
 * cycles and divide evenly into 3 or 4 samples; anything else is refused.
 * 384 MHz: 32 cycles, 4 samples of 8. 324 MHz: 27 cycles, 3 samples of 9.
 */
struct fj_usb_timing {
	u8 cycles_per_bit;
	u8 samples_per_bit;
	u8 tx_delay;		/* out pins,2 [tx_delay] */
	u8 rx_lead_delay;	/* nop [rx_lead_delay] after the start trigger */
	u8 rx_sample_delay;	/* in pins,2 [rx_sample_delay] */
};

bool fj_usb_timing(u32 sys_hz, struct fj_usb_timing *t);

/*
 * The sampling receiver, which the run meters replaced; the driver no longer
 * calls it, and the host tests keep it as the reference the run meters are
 * measured against. Recover bit cells from 2-bit samples (16 per word, first
 * in the low bits). Emits one state per bit and one FJ_USB_SE0 marker per end
 * of packet. Returns the number of states written.
 */
size_t fj_usb_recover(u8 *states, size_t max, const u32 *words,
		      size_t nwords, unsigned int samples_per_bit);

/*
 * The same state stream from the two run meters' captures. Two PIO machines run one eight-word program from one enable,
 * one on D+ and one on D-, each pushing a field a run of its own line - all ones less the run's count, two PIO cycles a
 * count: @width bytes (1 at full speed, 2 at low, where a cell is 108 counts), little-endian, as the DMA wrote them;
 * @ndp and @ndm count fields. @low_speed says which line idles high (D- for a low-speed device on a root port; behind a
 * hub low speed keeps full speed's polarity); @cell is a bit cell in PIO cycles (27 at full speed, 216 at low, at
 * divider 1). A capture opens with the host's own packet, whose first K moves both lines: each line's times run from
 * that edge, its first field (the idle before) unused.
 * @packets: stop after this many packets' ends (the one asked for is the last needed), or 0 for all.
 */
size_t fj_usb_from_runs(u8 *states, size_t max, const u8 *dp, size_t ndp, const u8 *dm, size_t ndm,
			bool low_speed, unsigned int cell, unsigned int width, unsigned int packets);

enum {
	FJ_USB_ENOPKT = -1,	/* fewer than @index + 1 packets */
	FJ_USB_ESTUFF = -2,	/* seven equal bits */
	FJ_USB_EFRAME = -3,	/* bad sync, partial byte or PID check */
	FJ_USB_ESIZE = -4,	/* larger than @out_max */
};

/*
 * Decode packet @index of a recovered state stream into @out (PID first, sync
 * stripped). Returns the byte count or a negative FJ_USB_E* code. Data CRCs
 * are the caller's to check with fj_usb_crc16_ok().
 */
int fj_usb_packet(u8 *out, size_t out_max, const u8 *states, size_t n,
		  unsigned int index);

/*
 * The sampler's capture end rule: the receive DMA keeps sampling
 * after the reply, so the capture ends once 16 consecutive new words repeat
 * the previous one (idle J, or SE0 with nothing attached). @now is the count
 * of words the DMA has written so far; returns true when the run is long enough.
 */
struct fj_usb_quiet {
	u32 last;
	unsigned int run;
	size_t seen;
};

bool fj_usb_quiet_step(struct fj_usb_quiet *q, const u32 *words, size_t now, unsigned int run);

/*
 * The run meters' end rule (rx_wait): the capture ends once neither line has made a run for @quiet_ns after
 * our own stream is out. A look reads the clock first (@before), then the runs written and whether our stream is still
 * going (@own). A change - new runs, or our stream - is stamped with @clock read after the look, and only then: an
 * interrupt between the first clock and the look then only makes the quiet look shorter. Stamped with @before, a look
 * that found our stream still going after a long interrupt dated it from before the interrupt, and the next look - our
 * stream just out, the device not yet answering - judged the line quiet and ended the capture before the reply (as
 * a 1 kHz NMI profiler's interrupts did). Returns true when the capture is to end.
 */
struct fj_usb_runs_quiet {
	u32 seen;
	s64 moved;
};

static inline void fj_usb_runs_quiet_start(struct fj_usb_runs_quiet *q, s64 start)
{
	q->seen = ~0u;
	q->moved = start;
}

bool fj_usb_runs_quiet_step(struct fj_usb_runs_quiet *q, s64 before, u32 runs, bool own, s64 (*clock)(void),
			    s64 quiet_ns);

#endif
