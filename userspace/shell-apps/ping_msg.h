/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * ping's messages: an ICMP echo request, and the reply that answers it as a raw socket hands it over (its IPv4
 * header first). Pure: no I/O. Host-tested by tests/test_net.py's PingMessages.
 */
#ifndef PING_MSG_H
#define PING_MSG_H
#include <stddef.h>
#include <stdint.h>
#include "tinymem.h"

/* the Internet checksum (RFC 1071) over n bytes */
static inline uint16_t ping_sum(const uint8_t *p, size_t n)
{
	uint32_t s = 0;
	size_t i;

	for (i = 0; i + 1 < n; i += 2)
		s += (uint32_t)p[i] << 8 | p[i + 1];
	if (n & 1)
		s += (uint32_t)p[n - 1] << 8;
	while (s >> 16)
		s = (s & 0xffff) + (s >> 16);
	return (uint16_t)~s;
}

/* an echo request (type 8) with id, seq and len bytes of pattern payload: its length */
static inline size_t ping_build(uint8_t *out, uint16_t id, uint16_t seq, size_t len)
{
	uint16_t s;
	size_t i;

	out[0] = 8;
	out[1] = 0;
	out[2] = out[3] = 0;
	out[4] = (uint8_t)(id >> 8);
	out[5] = (uint8_t)id;
	out[6] = (uint8_t)(seq >> 8);
	out[7] = (uint8_t)seq;
	for (i = 0; i < len; i++)
		out[8 + i] = (uint8_t)(0x20 + i);
	s = ping_sum(out, 8 + len);
	out[2] = (uint8_t)(s >> 8);
	out[3] = (uint8_t)s;
	return 8 + len;
}

/* a raw socket's datagram (IPv4 header, then ICMP): the sequence it answers when it is an echo reply (type 0) to id
 * with a correct checksum, else -1 */
static inline int ping_reply(const uint8_t *p, size_t n, uint16_t id)
{
	size_t ihl;

	if (n < 20 || (p[0] >> 4) != 4)
		return -1;
	ihl = (size_t)(p[0] & 15) * 4;
	if (ihl < 20 || n < ihl + 8)
		return -1;
	p += ihl;
	n -= ihl;
	if (p[0] != 0 || p[1] != 0 || ping_sum(p, n) != 0 || (uint16_t)(p[4] << 8 | p[5]) != id)
		return -1;
	return p[6] << 8 | p[7];
}

#endif
