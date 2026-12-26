/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * A stub resolver's messages, for ping by name and netup's time server (RFC 1035): one question for a name's IPv4
 * address (type A, class IN, recursion desired), the first address an answer gives, and the first `nameserver` line
 * of the resolver file netup writes. Pure: no I/O. Host-tested by tests/test_net.py's DnsMessages.
 *
 * A message is a 12-byte header (id; flags; the question, answer, authority and additional counts, big-endian), the
 * questions, then the answers. A name is labels of 1-63 bytes, each after its length, ended by a zero length or by a
 * two-byte pointer (top bits 11) to an earlier name; a name is at most 255 bytes.
 */
#ifndef DNS_MSG_H
#define DNS_MSG_H
#include <stddef.h>
#include <stdint.h>
#include "tinymem.h"

#define DNS_PORT	53
#define DNS_HDR		12
#define DNS_TYPE_A	1
#define DNS_CLASS_IN	1
#define DNS_NXDOMAIN	3

/* the question for name's address, id first: its length, or 0 when name is no host name or does not fit cap */
static inline size_t dns_query(uint8_t *out, size_t cap, uint16_t id, const char *name)
{
	size_t n = DNS_HDR, len = strlen(name), label = 0, i;

	if (len == 0 || len > 253 || cap < DNS_HDR + len + 2 + 4)
		return 0;
	memset(out, 0, DNS_HDR);
	out[0] = (uint8_t)(id >> 8);
	out[1] = (uint8_t)id;
	out[2] = 0x01;				/* RD: the server resolves it */
	out[5] = 1;				/* one question */
	for (i = 0; i <= len; i++) {
		if (i == len || name[i] == '.') {
			size_t k = i - label;

			if (k == 0 || k > 63)
				return 0;
			out[n++] = (uint8_t)k;
			memcpy(out + n, name + label, k);
			n += k;
			label = i + 1;
			if (i + 1 == len)	/* a final dot ends the name */
				break;
		}
	}
	out[n++] = 0;
	out[n++] = 0;
	out[n++] = DNS_TYPE_A;
	out[n++] = 0;
	out[n++] = DNS_CLASS_IN;
	return n;
}

/* the offset just past the name at off, or 0 when it runs past n or is not a name */
static inline size_t dns_skip_name(const uint8_t *p, size_t n, size_t off)
{
	size_t total = 0;

	while (off < n) {
		uint8_t k = p[off];

		if (k == 0)
			return off + 1;
		if ((k & 0xc0) == 0xc0)
			return off + 2 <= n ? off + 2 : 0;
		if (k & 0xc0)
			return 0;
		total += k + 1u;
		if (total > 255)
			return 0;
		off += k + 1u;
	}
	return 0;
}

/* the question at offset 12 of reply p repeats the question of query q (qn bytes): the same name, ASCII case
 * aside, written out without compression, and the same type and class. 1 when it does. */
static inline int dns_question_matches(const uint8_t *p, size_t n, const uint8_t *q, size_t qn)
{
	size_t at = DNS_HDR;

	if (qn < DNS_HDR + 1 + 4 || n < qn)
		return 0;
	while (at < qn - 4) {
		unsigned c = q[at], k;

		if (p[at] != c)			/* label length, or the terminating zero */
			return 0;
		for (k = 1; k <= c && c; k++) {
			unsigned a = p[at + k], b = q[at + k];

			if (a >= 'A' && a <= 'Z')
				a += 'a' - 'A';
			if (b >= 'A' && b <= 'Z')
				b += 'a' - 'A';
			if (a != b)
				return 0;
		}
		at += c + 1;
		if (!c)
			break;
	}
	if (at != qn - 4)
		return 0;
	return p[at] == q[at] && p[at + 1] == q[at + 1] && p[at + 2] == q[at + 2] && p[at + 3] == q[at + 3];
}

/*
 * The answer to query q (qn bytes) with id: 0 and the first IPv4 address in *addr (network order), -2 when the name
 * does not exist, -1 for anything else (another id, not a response, a server's error, a broken message, an answer to
 * another question, or no address in it)
 */
static inline int dns_answer(const uint8_t *p, size_t n, uint16_t id, const uint8_t *q, size_t qn, uint32_t *addr)
{
	size_t off = DNS_HDR;
	unsigned qd, an, i;

	if (n < DNS_HDR || (p[0] << 8 | p[1]) != id || !(p[2] & 0x80) || (p[2] & 0x78))
		return -1;
	qd = (unsigned)(p[4] << 8 | p[5]);
	if (qd != 1 || !dns_question_matches(p, n, q, qn))
		return -1;
	if ((p[3] & 15) == DNS_NXDOMAIN)
		return -2;
	if (p[3] & 15)
		return -1;
	an = (unsigned)(p[6] << 8 | p[7]);
	for (i = 0; i < qd; i++) {
		off = dns_skip_name(p, n, off);
		if (!off || off + 4 > n)
			return -1;
		off += 4;
	}
	for (i = 0; i < an; i++) {
		unsigned type, class, len;

		off = dns_skip_name(p, n, off);
		if (!off || off + 10 > n)
			return -1;
		type = (unsigned)(p[off] << 8 | p[off + 1]);
		class = (unsigned)(p[off + 2] << 8 | p[off + 3]);
		len = (unsigned)(p[off + 8] << 8 | p[off + 9]);
		off += 10;
		if (off + len > n)
			return -1;
		if (type == DNS_TYPE_A && class == DNS_CLASS_IN && len == 4) {
			memcpy(addr, p + off, 4);
			return 0;
		}
		off += len;			/* a CNAME before the address, say */
	}
	return -1;
}

/* the first `nameserver A.B.C.D` line of a resolver file's n bytes: 0 and *addr (network order), or -1 */
static inline int dns_resolv_server(const char *t, size_t n, uint32_t *addr)
{
	size_t i = 0;

	while (i < n) {
		size_t end = i, k;

		while (end < n && t[end] != '\n')
			end++;
		if (end - i > 11 && !memcmp(t + i, "nameserver", 10) && (t[i + 10] == ' ' || t[i + 10] == '\t')) {
			uint8_t b[4] = { 0 };
			unsigned part = 0, v = 0, digits = 0;

			for (k = i + 11; k < end && (t[k] == ' ' || t[k] == '\t'); k++)
				;
			for (; k <= end && part < 4; k++) {
				char c = k < end ? t[k] : 0;

				if (c >= '0' && c <= '9' && digits < 3) {
					v = v * 10 + (unsigned)(c - '0');
					digits++;
				} else if (digits && v <= 255 && ((c == '.' && part < 3) ||
							       (part == 3 && (c == 0 || c == ' ' || c == '\t' || c == '\r')))) {
					b[part++] = (uint8_t)v;
					v = digits = 0;
					if (part == 4) {
						memcpy(addr, b, 4);
						return 0;
					}
				} else {
					break;
				}
			}
		}
		i = end + 1;
	}
	return -1;
}

#endif
