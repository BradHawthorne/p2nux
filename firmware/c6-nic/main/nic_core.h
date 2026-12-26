/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * c6-nic's pure core (host-tested by tests/test_nic_core.c): the shared register map the host polls over SPI-HD's
 * RDBUF, and the frame header both directions carry over WRDMA/RDDMA. The layout is fixed little-endian at the
 * offsets below, not a C struct's, so the RP2350's driver reads it from this description, not from this file
 * (the host's side: kernel/files/drivers/net/fruitjam_c6).
 */
#ifndef NIC_CORE_H
#define NIC_CORE_H
#include <stddef.h>
#include <stdint.h>

#define NIC_MAGIC	0x4E364350u	/* "PC6N" in memory order */
#define NIC_VERSION	1u	/* 1: the station's frames (DATA, CMD, REPLY, EVENT) */

/* the shared registers (RDBUF from address 0) */
#define NIC_R_MAGIC	0x00u	/* u32 */
#define NIC_R_VERSION	0x04u	/* u16, then u16 flags */
#define NIC_R_BUILD	0x08u	/* 8 bytes: the build's git commit, short, NUL padded */
#define NIC_R_RX_ARMED	0x10u	/* u32: receive (WRDMA) buffers the C6 has armed, counting from boot */
#define NIC_R_TX_READY	0x14u	/* u32: frames the C6 has queued for the host (RDDMA), counting from boot */
#define NIC_R_TX_LEN	0x18u	/* u32: the next queued frame's length (header included), 0 if none */
#define NIC_R_RX_FRAMES	0x1Cu	/* u32: frames received and accepted */
#define NIC_R_TX_FRAMES	0x20u	/* u32: frames the host has read */
#define NIC_R_ERRORS	0x24u	/* u32: frames refused (bad header or type) */
#define NIC_R_MAC	0x28u	/* 6 bytes: the station MAC (version 1) */
#define NIC_R_LINK	0x2Eu	/* u8: 0 down, 1 joining, 2 up */
#define NIC_R_REASON	0x2Fu	/* u8: the last LINK_DOWN's reason, low byte */
#define NIC_R_EVENTS	0x30u	/* u32: EVENT frames queued since boot */
#define NIC_REGS_BYTES	0x34u

/* frames: u16 payload length, u8 type, u8 sequence, then the payload */
#define NIC_HDR		4u
#define NIC_PAYLOAD_MAX	1536u
#define NIC_FRAME_MAX	(NIC_HDR + NIC_PAYLOAD_MAX)
#define NIC_ECHO	0x01u	/* the C6 returns the frame unchanged */
#define NIC_DATA	0x10u	/* one Ethernet II frame, no FCS, both ways */
#define NIC_CMD		0x20u	/* host to the C6, u8 op, u8 tag, the op's fields */
#define NIC_REPLY	0x21u	/* C6 to host: u8 op, u8 tag, i16 status, the op's fields */
#define NIC_EVENT	0x22u	/* C6 to host: u8 event, its fields */
enum { NIC_OP_SCAN = 1, NIC_OP_JOIN, NIC_OP_LEAVE, NIC_OP_STATUS };
enum { NIC_EV_LINK_UP = 1, NIC_EV_LINK_DOWN, NIC_EV_SCAN_ENTRY, NIC_EV_SCAN_DONE };
enum { NIC_LINK_DOWN, NIC_LINK_JOINING, NIC_LINK_UP };
#define NIC_SINK	0x02u	/* counted and dropped (the host-to-C6 rate) */
#define NIC_SOURCE	0x03u	/* u32 count, u16 length: the C6 queues count frames (the C6-to-host rate) */
#define NIC_RX_ARMED_MAX 4u	/* receive buffers kept armed */
#define NIC_TXQ_MAX	2u	/* frames queued for the host at once */

#define NIC_E_MAGIC	-1
#define NIC_E_SHORT	-2
#define NIC_E_LEN	-3

struct nic_regs {
	uint32_t magic;
	uint16_t version, flags;
	char build[8];
	uint32_t rx_armed, tx_ready, tx_len, rx_frames, tx_frames, errors;
	uint8_t mac[6], link, reason;
	uint32_t events;
};

struct nic_frame {
	uint16_t len;
	uint8_t type, seq;
	const uint8_t *payload;
};

void nic_regs_init(struct nic_regs *r, const char *build);
void nic_regs_pack(const struct nic_regs *r, uint8_t out[NIC_REGS_BYTES]);
/* 0, or NIC_E_MAGIC when the magic is not there (a torn or foreign read) */
int nic_regs_unpack(const uint8_t in[NIC_REGS_BYTES], struct nic_regs *r);

/* the frame at b, whose buffer holds n bytes (a receive buffer may hold more than the frame): 0 or NIC_E_* */
int nic_frame_parse(const uint8_t *b, size_t n, struct nic_frame *f);
/* header and payload into out; the total length, or 0 when it does not fit or the payload is too long */
size_t nic_frame_build(uint8_t *out, size_t cap, uint8_t type, uint8_t seq, const uint8_t *payload, size_t len);

/* a CMD's payload, parsed strictly: JOIN's ssid 1-32, psk 0 or 8-63, auth_min 0-2, nothing left over */
struct nic_cmd {
	uint8_t op, tag, ssid_len, psk_len, auth_min;
	char ssid[32], psk[63];
};
/* 0, NIC_E_SHORT (a field missing), NIC_E_LEN (a length out of range or bytes left over), NIC_E_MAGIC (no such op) */
int nic_cmd_parse(const uint8_t *p, size_t n, struct nic_cmd *c);
/* a REPLY's or an EVENT's payload into out: its length, or 0 when it does not fit */
size_t nic_reply_build(uint8_t *out, size_t cap, uint8_t op, uint8_t tag, int16_t status, const uint8_t *fields,
		       size_t n);
size_t nic_event_build(uint8_t *out, size_t cap, uint8_t event, const uint8_t *fields, size_t n);

/* a SOURCE request's payload: u32 count, u16 length, then an optional u8 depth (frames queued at once, 1 to
 * NIC_TXQ_MAX; NIC_TXQ_MAX when absent). 0, NIC_E_SHORT (under 6 bytes) or NIC_E_LEN (a frame longer than
 * NIC_PAYLOAD_MAX, or a depth out of range) */
int nic_source_parse(const uint8_t *p, size_t n, uint32_t *count, uint16_t *len, uint8_t *depth);
/* SINK's payload as the host sends it: byte i is i's low 8 bits */
int nic_sink_ok(const uint8_t *p, size_t n);
/* SOURCE's payload byte i of frame seq, as the contract gives it */
static inline uint8_t nic_source_byte(uint32_t seq, uint32_t i)
{
	return (uint8_t)(seq * 31u + i * 7u + (i >> 8));
}

/* the frames queued for the host, oldest first: tx_len is the head's length, 0 when none */
struct nic_txq {
	uint32_t len[NIC_TXQ_MAX];
	unsigned int head, count;
};
void nic_txq_init(struct nic_txq *q);
int nic_txq_room(const struct nic_txq *q);
int nic_txq_push(struct nic_txq *q, uint32_t len);	/* 0, or NIC_E_LEN when full */
uint32_t nic_txq_head(const struct nic_txq *q);
void nic_txq_pop(struct nic_txq *q);

static inline size_t nic_frame_total(const struct nic_frame *f)
{
	return NIC_HDR + f->len;
}

#endif
