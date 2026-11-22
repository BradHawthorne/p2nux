// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * ping: root's raw ICMP socket (ping sockets are closed to every group by default), COUNT echo requests a second
 * apart, each waited for up to a second. A name is looked up by the stub resolver (resolve.c) in /etc/resolv.conf
 * (netup's servers), and the lookup is timed.
 *
 *   ping HOST [COUNT]   HOST an IPv4 address or a name, COUNT 4 (1-1000)
 *
 * One line at the end: `ping: to=HOST [addr=ADDRESS lookup_us=N ]sent=N received=N rtt_us_min=... rtt_us_avg=...
 * rtt_us_max=...`, status 0 when any answered; `ping: fail at=lookup why=WORD lookup_us=N` when the name has no
 * address.
 */
#include "ping_msg.h"
#include "resolve.h"
#include "tinynet.h"

static int fail(const char *at, const char *why, long e)
{
	struct p2_line l = { 0, { 0 } };

	p2_l_s(&l, "ping: fail at=");
	p2_l_s(&l, at);
	if (why) {
		p2_l_s(&l, " why=");
		p2_l_s(&l, why);
	} else {
		p2_l_s(&l, " errno=");
		p2_l_i(&l, -e);
	}
	p2_l_s(&l, "\n");
	p2_l_out(&l, P2_STDOUT);
	return 1;
}

int main(int argc, char **argv);
int main(int argc, char **argv)
{
	struct p2_sockaddr_in to = { P2_AF_INET, 0, 0, { 0 } };
	struct p2_line l = { 0, { 0 } };
	uint64_t min = ~0ull, max = 0, sum = 0, lookup = 0;
	uint8_t q[64], r[256];
	uint16_t id = (uint16_t)p2_getpid();
	unsigned count = 4;
	int seq, got = 0, named = 0;
	long fd;

	if (argc < 2 || argc > 3 || (argc > 2 && p2_atou(argv[2], &count)) || count < 1 || count > 1000) {
		p2_puts(P2_STDERR, "usage: ping HOST [COUNT]\n");
		return 64;
	}
	if (p2_inet_aton(argv[1], &to.addr)) {
		const char *why;
		uint64_t t0 = p2_now_us();
		int e = p2_resolve(argv[1], &to.addr, &why);

		lookup = p2_now_us() - t0;
		if (e) {
			p2_l_s(&l, "ping: fail at=lookup why=");
			p2_l_s(&l, why);
			p2_l_s(&l, " lookup_us=");
			p2_l_u(&l, lookup);
			p2_l_s(&l, "\n");
			p2_l_out(&l, P2_STDOUT);
			return 1;
		}
		named = 1;
	}
	fd = p2_socket(P2_AF_INET, P2_SOCK_RAW, P2_IPPROTO_ICMP);
	if (fd < 0)
		return fail("socket", 0, fd);
	for (seq = 0; seq < (int)count; seq++) {
		size_t n = ping_build(q, id, (uint16_t)seq, 32);
		uint64_t t0 = p2_now_us(), until = t0 + 1000000u;
		long s = p2_sendto((int)fd, q, n, 0, &to, sizeof(to));

		if (s < 0)
			return fail("send", 0, s);
		for (;;) {
			struct p2_pollfd p = { (int)fd, P2_POLLIN, 0 };
			uint64_t now = p2_now_us();
			long k;

			if (now >= until || p2_poll(&p, 1, (int)((until - now) / 1000u) + 1) <= 0)
				break;
			k = p2_recv((int)fd, r, sizeof(r));
			if (k > 0 && ping_reply(r, (size_t)k, id) == seq) {
				uint64_t rtt = p2_now_us() - t0;

				got++;
				sum += rtt;
				min = rtt < min ? rtt : min;
				max = rtt > max ? rtt : max;
				break;
			}
		}
		if (seq + 1 < (int)count)
			p2_sleep_ms((unsigned)((1000000u - (p2_now_us() - t0) % 1000000u) / 1000u));
	}
	p2_l_s(&l, "ping: to=");
	p2_l_s(&l, argv[1]);
	if (named) {
		p2_l_s(&l, " addr=");
		p2_l_ip(&l, to.addr);
		p2_l_s(&l, " lookup_us=");
		p2_l_u(&l, lookup);
	}
	p2_l_s(&l, " sent=");
	p2_l_u(&l, count);
	p2_l_s(&l, " received=");
	p2_l_u(&l, (unsigned)got);
	p2_l_s(&l, " rtt_us_min=");
	p2_l_u(&l, got ? min : 0);
	p2_l_s(&l, " rtt_us_avg=");
	p2_l_u(&l, got ? sum / (uint64_t)got : 0);
	p2_l_s(&l, " rtt_us_max=");
	p2_l_u(&l, max);
	p2_l_s(&l, "\n");
	p2_l_out(&l, P2_STDOUT);
	return got ? 0 : 1;
}
