// SPDX-License-Identifier: Apache-2.0
// Copyright (C) 2026 Brad Hawthorne
/* c6-nic's host tests: the shared register map's fixed layout and the frame header (nic_core.c). */
#include <stdio.h>
#include <string.h>
#include "nic_core.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

static unsigned int le32(const uint8_t *b)
{
	return b[0] | b[1] << 8 | b[2] << 16 | (unsigned int)b[3] << 24;
}

static void regs(void)
{
	struct nic_regs r, back;
	uint8_t b[NIC_REGS_BYTES];

	CHECK(NIC_REGS_BYTES <= 64);		/* the C6's shared buffer (SOC_SPI_MAXIMUM_BUFFER_SIZE) */
	nic_regs_init(&r, "0123abcd");
	r.rx_armed = 7;
	r.tx_ready = 0x01020304u;
	r.tx_len = 1514;
	r.rx_frames = 5;
	r.tx_frames = 4;
	r.errors = 1;
	memset(b, 0xAA, sizeof(b));
	nic_regs_pack(&r, b);
	/* the layout the host reads, byte for byte */
	CHECK(le32(b + NIC_R_MAGIC) == NIC_MAGIC);
	CHECK(!memcmp(b, "PC6N", 4));
	CHECK(b[NIC_R_VERSION] == NIC_VERSION && b[NIC_R_VERSION + 1] == 0);
	CHECK(!memcmp(b + NIC_R_BUILD, "0123abcd", 8));
	CHECK(le32(b + NIC_R_RX_ARMED) == 7);
	CHECK(b[NIC_R_TX_READY] == 0x04 && b[NIC_R_TX_READY + 3] == 0x01);
	CHECK(le32(b + NIC_R_TX_LEN) == 1514);
	CHECK(le32(b + NIC_R_RX_FRAMES) == 5 && le32(b + NIC_R_TX_FRAMES) == 4 && le32(b + NIC_R_ERRORS) == 1);
	CHECK(nic_regs_unpack(b, &back) == 0 && !memcmp(&back, &r, sizeof(r)));
	b[0] ^= 1;
	CHECK(nic_regs_unpack(b, &back) == NIC_E_MAGIC);	/* a torn or foreign read starts nothing */

	nic_regs_init(&r, "toolongbuildid");
	CHECK(!memcmp(r.build, "toolongb", 8));		/* truncated, never overrun */
	nic_regs_init(&r, "ab");
	CHECK(!memcmp(r.build, "ab\0\0\0\0\0\0", 8));
}

static void frames(void)
{
	uint8_t b[NIC_FRAME_MAX + 8], p[NIC_PAYLOAD_MAX];
	struct nic_frame f;
	size_t n;

	for (size_t i = 0; i < sizeof(p); i++)
		p[i] = (uint8_t)(i * 7);
	n = nic_frame_build(b, sizeof(b), NIC_ECHO, 9, p, 5);
	CHECK(n == NIC_HDR + 5);
	CHECK(b[0] == 5 && b[1] == 0 && b[2] == NIC_ECHO && b[3] == 9);
	CHECK(nic_frame_parse(b, n, &f) == 0 && f.len == 5 && f.type == NIC_ECHO && f.seq == 9 && f.payload == b + 4);
	CHECK(nic_frame_total(&f) == n);
	/* a DMA receive buffer is longer than the frame: trailing bytes are not the frame's */
	CHECK(nic_frame_parse(b, n + 3, &f) == 0 && f.len == 5);

	n = nic_frame_build(b, sizeof(b), NIC_ECHO, 0, p, NIC_PAYLOAD_MAX);
	CHECK(n == NIC_FRAME_MAX && nic_frame_parse(b, n, &f) == 0 && f.len == NIC_PAYLOAD_MAX);
	CHECK(nic_frame_build(b, sizeof(b), NIC_ECHO, 0, p, NIC_PAYLOAD_MAX + 1) == 0);	/* too long */
	CHECK(nic_frame_build(b, 6, NIC_ECHO, 0, p, 5) == 0);					/* too small a buffer */

	CHECK(nic_frame_parse(b, 3, &f) == NIC_E_SHORT);
	b[0] = 10;
	b[1] = 0;
	CHECK(nic_frame_parse(b, 8, &f) == NIC_E_LEN);		/* says 10, 4 arrived */
	b[0] = (uint8_t)((NIC_PAYLOAD_MAX + 1) & 0xff);
	b[1] = (uint8_t)((NIC_PAYLOAD_MAX + 1) >> 8);
	CHECK(nic_frame_parse(b, sizeof(b), &f) == NIC_E_LEN);
	b[0] = 0;
	b[1] = 0;
	CHECK(nic_frame_parse(b, 4, &f) == 0 && f.len == 0);	/* an empty payload is a frame */
}

/* SINK and SOURCE, and the queue of frames waiting for the host */
static void rates(void)
{
	uint8_t req[6] = { 0x10, 0x27, 0, 0, 0x00, 0x06 };	/* 10,000 frames of 1,536 B */
	struct nic_txq q;
	uint8_t req7[7] = { 0x10, 0x27, 0, 0, 0x40, 0x00, 1 }, sink[5] = { 0, 1, 2, 3, 4 };
	uint32_t count;
	uint16_t len;
	uint8_t depth;

	CHECK(NIC_SINK == 0x02 && NIC_SOURCE == 0x03);
	CHECK(nic_source_parse(req, 6, &count, &len, &depth) == 0 && count == 10000 && len == 1536);
	CHECK(depth == NIC_TXQ_MAX);						/* no depth byte: the full queue */
	CHECK(nic_source_parse(req7, 7, &count, &len, &depth) == 0 && len == 64 && depth == 1);
	req7[6] = 0;
	CHECK(nic_source_parse(req7, 7, &count, &len, &depth) == NIC_E_LEN);
	req7[6] = NIC_TXQ_MAX + 1;
	CHECK(nic_source_parse(req7, 7, &count, &len, &depth) == NIC_E_LEN);
	CHECK(nic_source_parse(req, 5, &count, &len, &depth) == NIC_E_SHORT);
	req[5] = 0x07;							/* 1,792 B: past a frame */
	CHECK(nic_source_parse(req, 6, &count, &len, &depth) == NIC_E_LEN);
	/* SINK's payload: byte i is i (low 8 bits), as the host sends it */
	CHECK(nic_sink_ok(sink, 5));
	sink[3] ^= 0x10;
	CHECK(!nic_sink_ok(sink, 5));
	CHECK(nic_sink_ok(sink, 0));
	/* the contract's payload byte: (seq * 31 + i * 7 + (i >> 8)) & 0xff */
	CHECK(nic_source_byte(0, 0) == 0 && nic_source_byte(1, 0) == 31 && nic_source_byte(0, 256) == (uint8_t)(7 * 256 + 1));
	CHECK(nic_source_byte(9, 3) == (uint8_t)(9 * 31 + 21));

	/* tx_len is the oldest queued frame's length; two at most */
	nic_txq_init(&q);
	CHECK(nic_txq_head(&q) == 0 && nic_txq_room(&q));
	CHECK(nic_txq_push(&q, 68) == 0 && nic_txq_push(&q, 1540) == 0);
	CHECK(!nic_txq_room(&q) && nic_txq_push(&q, 8) == NIC_E_LEN);
	CHECK(nic_txq_head(&q) == 68);
	nic_txq_pop(&q);
	CHECK(nic_txq_head(&q) == 1540 && nic_txq_room(&q));
	CHECK(nic_txq_push(&q, 12) == 0);					/* round the ring */
	nic_txq_pop(&q);
	CHECK(nic_txq_head(&q) == 12);
	nic_txq_pop(&q);
	CHECK(nic_txq_head(&q) == 0);
	nic_txq_pop(&q);							/* popping an empty queue is harmless */
	CHECK(nic_txq_head(&q) == 0 && nic_txq_room(&q));
}

/* link version 1: CMD parsed strictly, REPLY and EVENT built as the page lays them out */
static void control(void)
{
	static const uint8_t status[3] = { 2, 0xc4, 6 }, reason[2] = { 15, 0 };
	static const uint8_t mac[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };
	uint8_t b[128], out[64];
	struct nic_cmd c;
	size_t n;

	CHECK(NIC_DATA == 0x10 && NIC_CMD == 0x20 && NIC_REPLY == 0x21 && NIC_EVENT == 0x22);
	b[0] = NIC_OP_JOIN; b[1] = 7;
	b[2] = 4; memcpy(b + 3, "lab1", 4);
	b[7] = 8; memcpy(b + 8, "password", 8);
	b[16] = 2;
	CHECK(nic_cmd_parse(b, 17, &c) == 0 && c.op == NIC_OP_JOIN && c.tag == 7);
	CHECK(c.ssid_len == 4 && !memcmp(c.ssid, "lab1", 4) && c.psk_len == 8 && !memcmp(c.psk, "password", 8));
	CHECK(c.auth_min == 2);
	CHECK(nic_cmd_parse(b, 18, &c) == NIC_E_LEN);		/* a byte left over */
	CHECK(nic_cmd_parse(b, 16, &c) == NIC_E_SHORT);		/* auth_min missing */
	b[7] = 7;							/* a PSK of 7 is no WPA key */
	CHECK(nic_cmd_parse(b, 16, &c) == NIC_E_LEN);
	b[7] = 0; b[8] = 1;						/* an open network: no PSK */
	CHECK(nic_cmd_parse(b, 9, &c) == 0 && c.psk_len == 0 && c.auth_min == 1);
	b[2] = 0;							/* no SSID */
	CHECK(nic_cmd_parse(b, 9, &c) == NIC_E_LEN);
	b[2] = 33;
	CHECK(nic_cmd_parse(b, 40, &c) == NIC_E_LEN);			/* longer than 32 */
	b[0] = NIC_OP_JOIN; b[2] = 4; memcpy(b + 3, "lab1", 4); b[7] = 0; b[8] = 3;
	CHECK(nic_cmd_parse(b, 9, &c) == NIC_E_LEN);			/* no auth past WPA3 */
	b[0] = NIC_OP_SCAN;
	CHECK(nic_cmd_parse(b, 2, &c) == 0 && c.op == NIC_OP_SCAN);
	CHECK(nic_cmd_parse(b, 3, &c) == NIC_E_LEN);
	b[0] = 9;
	CHECK(nic_cmd_parse(b, 2, &c) == NIC_E_MAGIC);			/* no such op */
	CHECK(nic_cmd_parse(b, 1, &c) == NIC_E_SHORT);

	n = nic_reply_build(out, sizeof(out), NIC_OP_STATUS, 7, -2, status, sizeof(status));
	CHECK(n == 7 && out[0] == NIC_OP_STATUS && out[1] == 7 && out[2] == 0xfe && out[3] == 0xff && out[4] == 2);
	n = nic_event_build(out, sizeof(out), NIC_EV_LINK_DOWN, reason, sizeof(reason));
	CHECK(n == 3 && out[0] == NIC_EV_LINK_DOWN && out[1] == 15 && out[2] == 0);
	CHECK(nic_event_build(out, 2, NIC_EV_LINK_DOWN, reason, sizeof(reason)) == 0);	/* no room */

	/* version 1's registers: 52 bytes, the station MAC at 0x28, link and reason, the event count */
	{
		struct nic_regs r, back;
		uint8_t rb[NIC_REGS_BYTES];

		CHECK(NIC_REGS_BYTES == 0x34 && NIC_VERSION == 1);
		nic_regs_init(&r, "b1");
		memcpy(r.mac, mac, 6);
		r.link = NIC_LINK_UP;
		r.reason = 15;
		r.events = 0x01020304u;
		nic_regs_pack(&r, rb);
		CHECK(!memcmp(rb + NIC_R_MAC, mac, 6) && rb[NIC_R_LINK] == 2 && rb[NIC_R_REASON] == 15);
		CHECK(rb[NIC_R_EVENTS] == 4 && rb[NIC_R_EVENTS + 3] == 1 && rb[NIC_R_VERSION] == 1);
		CHECK(nic_regs_unpack(rb, &back) == 0 && !memcmp(back.mac, r.mac, 6) && back.link == 2 && back.events == r.events);
	}
}

int main(void)
{
	regs();
	frames();
	rates();
	control();
	printf("nic_core: %d checks, %d failed\n", checks, fails);
	return fails != 0;
}
