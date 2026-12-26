/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * netup's messages: the DHCP client's DISCOVER and REQUEST, an OFFER's or ACK's fields, SNTP's request and the
 * server's transmit time, and the resolver file's text. Pure: no I/O. Host-tested by tests/test_net.py's
 * NetupMessages.
 *
 * DHCP (RFC 2131 and 2132): a BOOTP message of 236 bytes, the magic cookie, then options. The client asks the server
 * to broadcast its answer (the BROADCAST flag), so a UDP socket can hear it before the interface has an address.
 * SNTP (RFC 4330): a 48-byte request in mode 3; the answer's transmit timestamp (seconds since 1900) less 2,208,988,800
 * is Unix time.
 */
#ifndef NETUP_MSG_H
#define NETUP_MSG_H
#include <stddef.h>
#include <stdint.h>
#include "tinymem.h"

enum { DHCP_DISCOVER = 1, DHCP_OFFER, DHCP_REQUEST, DHCP_DECLINE, DHCP_ACK, DHCP_NAK };
#define DHCP_MAGIC	0x63825363u
#define DHCP_MIN	300		/* RFC 1542's minimum BOOTP message, which some servers want */
#define NTP_UNIX_DELTA	2208988800u
#define NETUP_DNS_MAX	3

struct dhcp_lease {
	uint8_t type;			/* the message type option: OFFER, ACK or NAK */
	uint32_t yiaddr, server, mask, router, lease_s;	/* network order, as on the wire; lease_s host order */
	uint32_t t1_s, t2_s;		/* options 58 and 59 (renewal, rebinding), host order; 0 when not sent */
	uint32_t dns[NETUP_DNS_MAX], ntp[2];
	unsigned int ndns, nntp;
};

static inline void netup_put32(uint8_t *b, uint32_t v)	/* big-endian */
{
	b[0] = (uint8_t)(v >> 24);
	b[1] = (uint8_t)(v >> 16);
	b[2] = (uint8_t)(v >> 8);
	b[3] = (uint8_t)v;
}

static inline uint32_t netup_get32(const uint8_t *b)
{
	return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}

/* a DISCOVER (requested 0) or a REQUEST for requested from server (both in network order, as read): its length */
static inline size_t dhcp_build(uint8_t *out, size_t cap, uint8_t type, uint32_t xid, const uint8_t mac[6],
				uint32_t requested, uint32_t server)
{
	static const uint8_t want[] = { 1, 3, 6, 42, 51, 54 };	/* mask, router, DNS, NTP, lease, server */
	size_t n = 240;

	if (cap < DHCP_MIN)
		return 0;
	memset(out, 0, DHCP_MIN);
	out[0] = 1;				/* BOOTREQUEST */
	out[1] = 1;				/* Ethernet */
	out[2] = 6;
	netup_put32(out + 4, xid);
	out[10] = 0x80;				/* BROADCAST: answer so a socket with no address hears it */
	memcpy(out + 28, mac, 6);
	netup_put32(out + 236, DHCP_MAGIC);
	out[n++] = 53;
	out[n++] = 1;
	out[n++] = type;
	if (requested) {
		out[n++] = 50;
		out[n++] = 4;
		memcpy(out + n, &requested, 4);
		n += 4;
	}
	if (server) {
		out[n++] = 54;
		out[n++] = 4;
		memcpy(out + n, &server, 4);
		n += 4;
	}
	out[n++] = 55;
	out[n++] = sizeof(want);
	memcpy(out + n, want, sizeof(want));
	n += sizeof(want);
	out[n++] = 255;
	return n < DHCP_MIN ? DHCP_MIN : n;
}

/*
 * A REQUEST from a bound client (RFC 2131 4.3.2, RENEWING and REBINDING): its address in ciaddr, no requested
 * address or server option, and no BROADCAST flag (the answer comes to the address); its length
 */
static inline size_t dhcp_build_renew(uint8_t *out, size_t cap, uint32_t xid, const uint8_t mac[6], uint32_t ciaddr)
{
	size_t n = dhcp_build(out, cap, DHCP_REQUEST, xid, mac, 0, 0);

	if (n) {
		out[10] = 0;
		memcpy(out + 12, &ciaddr, 4);
	}
	return n;
}

#define NETUP_LEASE_FOREVER 0xffffffffu

/*
 * When a lease is renewed (T1) and rebound (T2), in seconds after it was bound: the server's own times when they
 * fall in order inside the lease, else RFC 2131's 1/2 and 7/8 (4.4.5). An infinite lease is never renewed (both
 * NETUP_LEASE_FOREVER)
 */
static inline void dhcp_times(const struct dhcp_lease *l, uint32_t *t1, uint32_t *t2)
{
	uint32_t lease = l->lease_s;

	if (lease == NETUP_LEASE_FOREVER) {
		*t1 = *t2 = NETUP_LEASE_FOREVER;
		return;
	}
	*t1 = l->t1_s && l->t1_s < lease ? l->t1_s : lease / 2;
	*t2 = l->t2_s && l->t2_s < lease && l->t2_s >= *t1 ? l->t2_s : lease - lease / 8;
	if (*t2 < *t1)
		*t2 = *t1;
}

/*
 * How long a renewing or rebinding client waits for an answer before asking again: half the time left to edge
 * (T2 while renewing, the lease's end while rebinding), but at least 60 s, and never past edge (4.4.5); in ms
 */
static inline uint64_t dhcp_retry_ms(uint64_t now_ms, uint64_t edge_ms)
{
	uint64_t left = edge_ms > now_ms ? edge_ms - now_ms : 0, half = left / 2;

	return half >= 60000 ? half : left;
}

/* a server's answer to xid: 0, or -1 when it is not a BOOTREPLY to us with the magic and a message type */
static inline int dhcp_parse(const uint8_t *p, size_t n, uint32_t xid, struct dhcp_lease *l)
{
	size_t i = 240;

	memset(l, 0, sizeof(*l));
	if (n < 241 || p[0] != 2 || netup_get32(p + 4) != xid || netup_get32(p + 236) != DHCP_MAGIC)
		return -1;
	memcpy(&l->yiaddr, p + 16, 4);
	while (i < n && p[i] != 255) {
		uint8_t code = p[i], len;
		const uint8_t *v;
		unsigned int k;

		if (code == 0) {		/* pad */
			i++;
			continue;
		}
		if (i + 2 > n || i + 2 + p[i + 1] > n)
			return -1;
		len = p[i + 1];
		v = p + i + 2;
		if (code == 53 && len == 1)
			l->type = v[0];
		else if (code == 54 && len == 4)
			memcpy(&l->server, v, 4);
		else if (code == 1 && len == 4)
			memcpy(&l->mask, v, 4);
		else if (code == 3 && len >= 4)
			memcpy(&l->router, v, 4);
		else if (code == 51 && len == 4)
			l->lease_s = netup_get32(v);
		else if (code == 58 && len == 4)
			l->t1_s = netup_get32(v);
		else if (code == 59 && len == 4)
			l->t2_s = netup_get32(v);
		else if (code == 6)
			for (k = 0; k + 4 <= len && l->ndns < NETUP_DNS_MAX; k += 4)
				memcpy(&l->dns[l->ndns++], v + k, 4);
		else if (code == 42)
			for (k = 0; k + 4 <= len && l->nntp < 2; k += 4)
				memcpy(&l->ntp[l->nntp++], v + k, 4);
		i += 2 + len;
	}
	return l->type ? 0 : -1;
}

/* SNTP's request: 48 bytes, LI 0, version 4, mode 3 (client), and nonce (8 bytes) as its transmit timestamp,
 * which the server copies into the reply's originate timestamp */
static inline void sntp_build(uint8_t out[48], const uint8_t nonce[8])
{
	memset(out, 0, 48);
	out[0] = (4 << 3) | 3;
	memcpy(out + 40, nonce, 8);
}

/* the server's transmit time as Unix seconds and microseconds: 0, or -1 for no answer (not mode 4, stratum 0, a
 * kiss-of-death, a zero time, or an originate timestamp other than the nonce sent, which is a reply to another
 * request or a forgery) */
static inline int sntp_parse(const uint8_t *p, size_t n, const uint8_t nonce[8], uint32_t *sec, uint32_t *usec)
{
	uint32_t s, f;

	if (n < 48 || (p[0] & 7) != 4 || p[1] == 0 || p[1] > 15)
		return -1;
	if (memcmp(p + 24, nonce, 8))
		return -1;
	s = netup_get32(p + 40);
	f = netup_get32(p + 44);
	if (!s || s < NTP_UNIX_DELTA)
		return -1;
	*sec = s - NTP_UNIX_DELTA;
	*usec = (uint32_t)(((uint64_t)f * 1000000u) >> 32);
	return 0;
}

/* an address (network order) as dotted text into out (16 bytes) */
static inline void netup_ip(char *out, uint32_t a)
{
	const uint8_t *b = (const uint8_t *)&a;
	char *o = out;
	int i;

	for (i = 0; i < 4; i++) {
		unsigned int v = b[i], d = v >= 100 ? 100 : v >= 10 ? 10 : 1;

		for (; d; d /= 10)
			*o++ = (char)('0' + v / d % 10);
		*o++ = i < 3 ? '.' : 0;
	}
}

/* the resolver file's text for the lease's DNS servers: its length */
static inline size_t resolv_text(char *out, size_t cap, const struct dhcp_lease *l)
{
	size_t n = 0;
	unsigned int i;

	for (i = 0; i < l->ndns && n + 28 < cap; i++) {
		char ip[16];

		netup_ip(ip, l->dns[i]);
		memcpy(out + n, "nameserver ", 11);
		n += 11;
		strcpy(out + n, ip);
		n += strlen(ip);
		out[n++] = '\n';
	}
	out[n] = 0;
	return n;
}

#endif
