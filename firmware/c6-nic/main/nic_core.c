// SPDX-License-Identifier: Apache-2.0
// Copyright (C) 2026 Brad Hawthorne
/* c6-nic, pure C part. See nic_core.h. */
#include <string.h>
#include "nic_core.h"

static void put16(uint8_t *b, uint16_t v)
{
	b[0] = (uint8_t)v;
	b[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *b, uint32_t v)
{
	put16(b, (uint16_t)v);
	put16(b + 2, (uint16_t)(v >> 16));
}

static uint16_t get16(const uint8_t *b)
{
	return (uint16_t)(b[0] | b[1] << 8);
}

static uint32_t get32(const uint8_t *b)
{
	return get16(b) | (uint32_t)get16(b + 2) << 16;
}

void nic_regs_init(struct nic_regs *r, const char *build)
{
	size_t i;

	memset(r, 0, sizeof(*r));
	r->magic = NIC_MAGIC;
	r->version = NIC_VERSION;
	for (i = 0; i < sizeof(r->build) && build[i]; i++)
		r->build[i] = build[i];
}

void nic_regs_pack(const struct nic_regs *r, uint8_t out[NIC_REGS_BYTES])
{
	put32(out + NIC_R_MAGIC, r->magic);
	put16(out + NIC_R_VERSION, r->version);
	put16(out + NIC_R_VERSION + 2, r->flags);
	memcpy(out + NIC_R_BUILD, r->build, sizeof(r->build));
	put32(out + NIC_R_RX_ARMED, r->rx_armed);
	put32(out + NIC_R_TX_READY, r->tx_ready);
	put32(out + NIC_R_TX_LEN, r->tx_len);
	put32(out + NIC_R_RX_FRAMES, r->rx_frames);
	put32(out + NIC_R_TX_FRAMES, r->tx_frames);
	put32(out + NIC_R_ERRORS, r->errors);
	memcpy(out + NIC_R_MAC, r->mac, sizeof(r->mac));
	out[NIC_R_LINK] = r->link;
	out[NIC_R_REASON] = r->reason;
	put32(out + NIC_R_EVENTS, r->events);
}

int nic_regs_unpack(const uint8_t in[NIC_REGS_BYTES], struct nic_regs *r)
{
	if (get32(in + NIC_R_MAGIC) != NIC_MAGIC)
		return NIC_E_MAGIC;
	memset(r, 0, sizeof(*r));
	r->magic = NIC_MAGIC;
	r->version = get16(in + NIC_R_VERSION);
	r->flags = get16(in + NIC_R_VERSION + 2);
	memcpy(r->build, in + NIC_R_BUILD, sizeof(r->build));
	r->rx_armed = get32(in + NIC_R_RX_ARMED);
	r->tx_ready = get32(in + NIC_R_TX_READY);
	r->tx_len = get32(in + NIC_R_TX_LEN);
	r->rx_frames = get32(in + NIC_R_RX_FRAMES);
	r->tx_frames = get32(in + NIC_R_TX_FRAMES);
	r->errors = get32(in + NIC_R_ERRORS);
	memcpy(r->mac, in + NIC_R_MAC, sizeof(r->mac));
	r->link = in[NIC_R_LINK];
	r->reason = in[NIC_R_REASON];
	r->events = get32(in + NIC_R_EVENTS);
	return 0;
}

int nic_frame_parse(const uint8_t *b, size_t n, struct nic_frame *f)
{
	if (n < NIC_HDR)
		return NIC_E_SHORT;
	f->len = get16(b);
	if (f->len > NIC_PAYLOAD_MAX || NIC_HDR + (size_t)f->len > n)
		return NIC_E_LEN;
	f->type = b[2];
	f->seq = b[3];
	f->payload = b + NIC_HDR;
	return 0;
}

size_t nic_frame_build(uint8_t *out, size_t cap, uint8_t type, uint8_t seq, const uint8_t *payload, size_t len)
{
	if (len > NIC_PAYLOAD_MAX || NIC_HDR + len > cap)
		return 0;
	put16(out, (uint16_t)len);
	out[2] = type;
	out[3] = seq;
	memcpy(out + NIC_HDR, payload, len);
	return NIC_HDR + len;
}

int nic_source_parse(const uint8_t *p, size_t n, uint32_t *count, uint16_t *len, uint8_t *depth)
{
	if (n < 6)
		return NIC_E_SHORT;
	*depth = n > 6 ? p[6] : NIC_TXQ_MAX;
	if (!*depth || *depth > NIC_TXQ_MAX)
		return NIC_E_LEN;
	*count = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
	*len = (uint16_t)(p[4] | p[5] << 8);
	return *len > NIC_PAYLOAD_MAX ? NIC_E_LEN : 0;
}

int nic_sink_ok(const uint8_t *p, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++)
		if (p[i] != (uint8_t)i)
			return 0;
	return 1;
}

void nic_txq_init(struct nic_txq *q)
{
	q->head = q->count = 0;
}

int nic_txq_room(const struct nic_txq *q)
{
	return q->count < NIC_TXQ_MAX;
}

int nic_txq_push(struct nic_txq *q, uint32_t len)
{
	if (!nic_txq_room(q))
		return NIC_E_LEN;
	q->len[(q->head + q->count++) % NIC_TXQ_MAX] = len;
	return 0;
}

uint32_t nic_txq_head(const struct nic_txq *q)
{
	return q->count ? q->len[q->head] : 0;
}

void nic_txq_pop(struct nic_txq *q)
{
	if (!q->count)
		return;
	q->head = (q->head + 1) % NIC_TXQ_MAX;
	q->count--;
}

/* a string field: u8 length, then the bytes; NIC_E_SHORT when they run past n, NIC_E_LEN outside lo..hi */
static int take_string(const uint8_t *p, size_t n, size_t *at, char *dst, uint8_t *len, size_t lo, size_t hi)
{
	if (*at >= n)
		return NIC_E_SHORT;
	*len = p[(*at)++];
	if (*len < lo || *len > hi)
		return NIC_E_LEN;
	if (*at + *len > n)
		return NIC_E_SHORT;
	memcpy(dst, p + *at, *len);
	*at += *len;
	return 0;
}

int nic_cmd_parse(const uint8_t *p, size_t n, struct nic_cmd *c)
{
	size_t at = 2;
	int ret;

	memset(c, 0, sizeof(*c));
	if (n < 2)
		return NIC_E_SHORT;
	c->op = p[0];
	c->tag = p[1];
	switch (c->op) {
	case NIC_OP_SCAN:
	case NIC_OP_LEAVE:
	case NIC_OP_STATUS:
		break;
	case NIC_OP_JOIN:
		ret = take_string(p, n, &at, c->ssid, &c->ssid_len, 1, sizeof(c->ssid));
		if (!ret)
			ret = take_string(p, n, &at, c->psk, &c->psk_len, 0, sizeof(c->psk));
		if (!ret && c->psk_len && c->psk_len < 8)
			ret = NIC_E_LEN;			/* a WPA passphrase is 8 to 63 */
		if (ret)
			return ret;
		if (at >= n)
			return NIC_E_SHORT;
		c->auth_min = p[at++];
		if (c->auth_min > 2)
			return NIC_E_LEN;
		break;
	default:
		return NIC_E_MAGIC;
	}
	return at == n ? 0 : NIC_E_LEN;
}

size_t nic_reply_build(uint8_t *out, size_t cap, uint8_t op, uint8_t tag, int16_t status, const uint8_t *fields,
		       size_t n)
{
	if (cap < 4 + n)
		return 0;
	out[0] = op;
	out[1] = tag;
	put16(out + 2, (uint16_t)status);
	if (n)
		memcpy(out + 4, fields, n);
	return 4 + n;
}

size_t nic_event_build(uint8_t *out, size_t cap, uint8_t event, const uint8_t *fields, size_t n)
{
	if (cap < 1 + n)
		return 0;
	out[0] = event;
	if (n)
		memcpy(out + 1, fields, n);
	return 1 + n;
}
