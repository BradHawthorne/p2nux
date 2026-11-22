/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * The C6 link's contract, the RP2350's side: c6-nic's shared registers and frames over the ESP32-C6's SPI-HD slave,
 * version 1. Pure: no I/O, no allocation.
 *
 * Transactions: a command byte, an address byte (and a dummy byte for the buffer and DMA commands), then the data.
 * The registers are a 52-byte block read with RDBUF at address 0; a frame goes to the C6 as WRDMA ended by WR_END,
 * and comes from it as RDDMA ended by INT0.
 *
 * Ownership is in the counters, never in an interrupt: the host may send a frame while rx_armed > rx_frames + errors,
 * and read one while tx_ready > tx_frames. The counters run from the C6's boot and wrap at 2^32.
 *
 * A frame is a 4-byte header (u16 payload length, little-endian; u8 type; u8 sequence), the payload, zero padding to
 * a multiple of 4. DATA is one Ethernet II frame without FCS, both ways; CMD goes to the C6 (u8 op, u8 tag, the op's
 * fields), REPLY (u8 op, u8 tag, i16 status, fields) and EVENT (u8 event, fields) come back. The commands and their
 * replies pass through /dev/c6ctl untouched: the kernel reads only the link events.
 */
#ifndef FRUITJAM_C6_PROTO_H
#define FRUITJAM_C6_PROTO_H

#include <linux/errno.h>
#include <linux/string.h>
#include <linux/types.h>

/* SPI-HD commands, one data line */
#define FJ_HD_RDBUF		0x02
#define FJ_HD_WRDMA		0x03
#define FJ_HD_RDDMA		0x04
#define FJ_HD_WR_END		0x07
#define FJ_HD_INT0		0x08
#define FJ_HD_ADDR_SPACE	72

#define FJ_NIC_MAGIC		0x4E364350u	/* "PC6N" in memory order */
#define FJ_NIC_REGS_BYTES	0x34u
#define FJ_NIC_BUILD_BYTES	8u
#define FJ_NIC_HDR		4u
#define FJ_NIC_PAYLOAD_MAX	1536u
#define FJ_NIC_FRAME_MAX	(FJ_NIC_HDR + FJ_NIC_PAYLOAD_MAX)
#define FJ_NIC_DATA		0x10u
#define FJ_NIC_CMD		0x20u
#define FJ_NIC_REPLY		0x21u
#define FJ_NIC_EVENT		0x22u
#define FJ_NIC_EV_LINK_UP	1u
#define FJ_NIC_EV_LINK_DOWN	2u
#define FJ_NIC_LINK_UP		2u		/* the link byte: 0 down, 1 joining, 2 up */

struct fj_nic_regs {
	u32 magic;
	u16 version, flags;
	char build[FJ_NIC_BUILD_BYTES + 1];	/* NUL padded on the wire; terminated here */
	u32 rx_armed, tx_ready, tx_len, rx_frames, tx_frames, errors;
	u8 mac[6], link, reason;
	u32 events;
};

struct fj_nic_frame {
	u16 len;
	u8 type, seq;
	const u8 *payload;
};

/* the phase bytes of one transaction into out (3 bytes at most); their count */
static inline int fj_hd_phase(u8 *out, u8 cmd, u32 addr)
{
	out[0] = cmd;
	out[1] = (u8)(addr % FJ_HD_ADDR_SPACE);
	if (cmd == FJ_HD_WR_END || cmd == FJ_HD_INT0)
		return 2;
	out[2] = 0;
	return 3;
}

static inline u32 fj_nic_le32(const u8 *b)
{
	return (u32)b[0] | (u32)b[1] << 8 | (u32)b[2] << 16 | (u32)b[3] << 24;
}

/* the registers from RDBUF's 52 bytes: 0, or -EPROTO when the magic is not there (a torn or foreign read) */
static inline int fj_nic_regs_unpack(const u8 *b, struct fj_nic_regs *r)
{
	r->magic = fj_nic_le32(b);
	if (r->magic != FJ_NIC_MAGIC)
		return -EPROTO;
	r->version = (u16)(b[4] | b[5] << 8);
	r->flags = (u16)(b[6] | b[7] << 8);
	memcpy(r->build, b + 8, FJ_NIC_BUILD_BYTES);
	r->build[FJ_NIC_BUILD_BYTES] = 0;
	r->rx_armed = fj_nic_le32(b + 0x10);
	r->tx_ready = fj_nic_le32(b + 0x14);
	r->tx_len = fj_nic_le32(b + 0x18);
	r->rx_frames = fj_nic_le32(b + 0x1C);
	r->tx_frames = fj_nic_le32(b + 0x20);
	r->errors = fj_nic_le32(b + 0x24);
	memcpy(r->mac, b + 0x28, 6);
	r->link = b[0x2E];
	r->reason = b[0x2F];
	r->events = fj_nic_le32(b + 0x30);
	return 0;
}

/* receive buffers waiting on the C6 for the host's frames (counts wrap: a signed difference) */
static inline int fj_nic_send_room(const struct fj_nic_regs *r)
{
	return (int)(u32)(r->rx_armed - r->rx_frames - r->errors);
}

/* a frame waits for the host to read it */
static inline bool fj_nic_can_read(const struct fj_nic_regs *r)
{
	return (int)(u32)(r->tx_ready - r->tx_frames) > 0;
}

/* a frame's length on the wire: padded to a multiple of 4 */
static inline u32 fj_nic_wire_len(u32 n)
{
	return (n + 3u) & ~3u;
}

/* header and payload into out, zero padded to the wire length; that length, or 0 when it does not fit */
static inline int fj_nic_frame_build(u8 *out, int cap, u8 type, u8 seq, const u8 *payload, u32 len)
{
	u32 n = FJ_NIC_HDR + len, wire = fj_nic_wire_len(n);

	if (len > FJ_NIC_PAYLOAD_MAX || cap < 0 || wire > (u32)cap)
		return 0;
	out[0] = (u8)len;
	out[1] = (u8)(len >> 8);
	out[2] = type;
	out[3] = seq;
	if (len)
		memcpy(out + FJ_NIC_HDR, payload, len);
	memset(out + n, 0, wire - n);
	return (int)wire;
}

/* the frame in n bytes at in: 0, or -EPROTO for a short header or a length past the bytes there */
static inline int fj_nic_frame_parse(const u8 *in, u32 n, struct fj_nic_frame *f)
{
	if (n < FJ_NIC_HDR)
		return -EPROTO;
	f->len = (u16)(in[0] | in[1] << 8);
	f->type = in[2];
	f->seq = in[3];
	f->payload = in + FJ_NIC_HDR;
	if (f->len > FJ_NIC_PAYLOAD_MAX || FJ_NIC_HDR + f->len > n)
		return -EPROTO;
	return 0;
}

#endif /* FRUITJAM_C6_PROTO_H */
