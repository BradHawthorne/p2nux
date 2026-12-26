// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * netup: an interface's address, its resolver and the clock, in one program. DHCP over a UDP socket on port 68, each
 * message sent out of the interface by IP_PKTINFO and the server asked to broadcast its answer (so no packet socket,
 * and no SO_BINDTODEVICE, which Linux builds only with NETDEVICES: wlan0 is the machine's own); the lease's address,
 * mask and default route set by ioctl; the lease's DNS servers written to the resolver file; one SNTP query to the
 * lease's NTP server (else the router, else pool.ntp.org by name) setting the clock.
 *
 *   netup [-r] [IFACE [RESOLV]]   IFACE wlan0, RESOLV /tmp/run/resolv.conf (init's runtime directory, root's alone:
 *                                 the root filesystem is read-only, and /etc/resolv.conf points there)
 *
 * One line at the end for people and probes: `netup: ip=... mask=... router=... dns=... lease_s=... dhcp_ms=...
 * ntp=... offset_ms=...`, or `netup: fail at=STEP ...` and status 1.
 *
 * With -r it stays, in the foreground (no MMU, so no fork: whoever starts it keeps it, init at boot or a shell's &):
 * it renews the lease at T1 by asking its server, rebinds at T2 by asking any, and at the lease's end, or on a NAK,
 * takes the address away and leases again from the start; it sets the clock again each day. SIGUSR1 renews at once.
 * Its state is one line in /tmp/run/netup, rewritten whole at each change.
 */
#include "netup_msg.h"
#include "resolve.h"
#include "tinynet.h"

#define NETUP_STATE	"/tmp/run/netup"
#define NETUP_NTP_POOL	"pool.ntp.org"	/* when the lease's time server and the router are silent */
#define DAY_MS		86400000ull
#define NAP_MAX_MS	3600000u	/* the longest single wait: poll takes an int */
#define U64_MAX		0xffffffffffffffffull

struct net {
	const char *ifname, *resolv;
	int fd;				/* UDP port 68, kept for the program's life */
	int ifindex;			/* where every DHCP message goes out */
	uint8_t mac[6];
	struct dhcp_lease ack;
	uint64_t bound_ms;		/* when ack was taken, monotonic */
	unsigned int renewals, rebinds, leases;
	char ntp[17];
	long long offset_ms;
};

static volatile int renew_now;

static void on_usr1(int sig)
{
	(void)sig;
	renew_now = 1;
}

static int fail(const char *at, const char *why)
{
	struct p2_line l = { 0, { 0 } };

	p2_l_s(&l, "netup: fail at=");
	p2_l_s(&l, at);
	p2_l_s(&l, " why=");
	p2_l_s(&l, why);
	p2_l_s(&l, "\n");
	p2_l_out(&l, P2_STDOUT);
	return 1;
}

/* a system call's failure, its errno as a number */
static int fail_os(const char *at, long ret)
{
	struct p2_line l = { 0, { 0 } };

	p2_l_s(&l, "netup: fail at=");
	p2_l_s(&l, at);
	p2_l_s(&l, " errno=");
	p2_l_i(&l, -ret);
	p2_l_s(&l, "\n");
	p2_l_out(&l, P2_STDOUT);
	return 1;
}

/* wait ms, or less when a signal comes */
static void nap(uint64_t ms)
{
	p2_poll(0, 0, (int)(ms < NAP_MAX_MS ? ms : NAP_MAX_MS));
}

/* one answer of type want to xid within ms: 0, -1 when none came, -2 on a NAK */
static int await(int fd, uint32_t xid, uint8_t want, uint64_t ms, struct dhcp_lease *l)
{
	uint8_t b[600];
	uint64_t until = p2_now_ms() + ms;

	for (;;) {
		struct p2_pollfd p = { fd, P2_POLLIN, 0 };
		uint64_t now = p2_now_ms(), left = until - now;
		long n, r;

		if (now >= until)
			return -1;
		r = p2_poll(&p, 1, (int)(left < NAP_MAX_MS ? left : NAP_MAX_MS));
		if (r == -P2_EINTR || r == 0)
			continue;
		if (r < 0)
			return -1;
		n = p2_recv(fd, b, sizeof(b));
		if (n > 0 && !dhcp_parse(b, (size_t)n, xid, l) && (l->type == want || l->type == DHCP_NAK))
			return l->type == want ? 0 : -2;
	}
}

static void ifname_set(struct p2_ifreq *r, const char *ifname)
{
	unsigned i;

	memset(r, 0, sizeof(*r));
	for (i = 0; ifname[i] && i < P2_IFNAMSIZ - 1; i++)
		r->name[i] = ifname[i];
}

static long ifreq_addr(int fd, unsigned long req, const char *ifname, uint32_t addr)
{
	struct p2_ifreq r;
	struct p2_sockaddr_in a = { P2_AF_INET, 0, addr, { 0 } };

	ifname_set(&r, ifname);
	memcpy(&r.u.addr, &a, sizeof(a));
	return p2_ioctl(fd, req, &r);
}

static uint32_t new_xid(const struct net *n)
{
	return (uint32_t)(p2_now_ms() * 2654435761u) ^ ((uint32_t)n->mac[4] << 8 | n->mac[5]);
}

/* the interface up and its DHCP socket: 0, or fail()'s status */
static int net_open(struct net *n)
{
	struct p2_sockaddr_in me = { P2_AF_INET, 0, 0, { 0 } };
	struct p2_ifreq r;
	int one = 1;
	long ret;

	me.port = p2_htons(68);
	ret = p2_socket(P2_AF_INET, P2_SOCK_DGRAM, 0);
	if (ret < 0)
		return fail_os("socket", ret);
	n->fd = (int)ret;
	ifname_set(&r, n->ifname);
	ret = p2_ioctl(n->fd, P2_SIOCGIFHWADDR, &r);
	if (ret)
		return fail_os("hwaddr", ret);
	memcpy(n->mac, r.u.addr.data, 6);
	ret = p2_ioctl(n->fd, P2_SIOCGIFINDEX, &r);
	if (ret)
		return fail_os("index", ret);
	n->ifindex = r.u.index;
	if (p2_ioctl(n->fd, P2_SIOCGIFFLAGS, &r) == 0) {
		r.u.flags |= P2_IFF_UP;
		ret = p2_ioctl(n->fd, P2_SIOCSIFFLAGS, &r);
		if (ret)
			return fail_os("up", ret);
	}
	ret = p2_setsockopt(n->fd, P2_SOL_SOCKET, P2_SO_REUSEADDR, &one, sizeof(one));
	if (!ret)
		ret = p2_setsockopt(n->fd, P2_SOL_SOCKET, P2_SO_BROADCAST, &one, sizeof(one));
	if (!ret)
		ret = p2_bind(n->fd, &me, sizeof(me));
	return ret ? fail_os("bind", ret) : 0;
}

/* one DHCP message to port 67 of to (network order), out of the interface whatever the routes say; sendmsg's result */
static long send_dhcp(const struct net *n, const uint8_t *m, size_t len, uint32_t to)
{
	struct p2_sockaddr_in dst = { P2_AF_INET, 0, to, { 0 } };
	struct p2_iovec v = { m, len };
	struct p2_cmsg_pktinfo c = { sizeof(c), P2_IPPROTO_IP, P2_IP_PKTINFO, n->ifindex, 0, 0 };
	struct p2_msghdr h = { &dst, sizeof(dst), &v, 1, &c, sizeof(c), 0 };

	dst.port = p2_htons(67);
	return p2_sendmsg(n->fd, &h, 0);
}

/* a lease from the start (DISCOVER, OFFER, REQUEST, ACK) into n->ack: 0, or fail()'s status */
static int lease(struct net *n)
{
	struct dhcp_lease offer;
	uint8_t m[600];
	uint32_t xid = new_xid(n);
	int tries, got = -1;
	size_t len;
	long ret;

	for (tries = 0; tries < 3 && got; tries++) {
		len = dhcp_build(m, sizeof(m), DHCP_DISCOVER, xid + (uint32_t)tries, n->mac, 0, 0);
		ret = send_dhcp(n, m, len, P2_INADDR_BROADCAST);
		if (ret < 0)
			return fail_os("discover", ret);
		got = await(n->fd, xid + (uint32_t)tries, DHCP_OFFER, 3000u << tries, &offer);
	}
	if (got)
		return fail("offer", "no server answered");
	xid += (uint32_t)(tries - 1);
	for (tries = 0, got = -1; tries < 3 && got == -1; tries++) {
		len = dhcp_build(m, sizeof(m), DHCP_REQUEST, xid, n->mac, offer.yiaddr, offer.server);
		ret = send_dhcp(n, m, len, P2_INADDR_BROADCAST);
		if (ret < 0)
			return fail_os("request", ret);
		got = await(n->fd, xid, DHCP_ACK, 3000, &n->ack);
	}
	if (got)
		return fail("ack", got == -2 ? "a NAK" : "no ACK");
	if (!n->ack.mask) {
		const uint8_t m24[4] = { 255, 255, 255, 0 };

		memcpy(&n->ack.mask, m24, 4);
	}
	if (!n->ack.lease_s)
		n->ack.lease_s = 3600;		/* RFC 2131 has the server send one; a missing one is read as an hour */
	n->bound_ms = p2_now_ms();
	return 0;
}

/* the lease's address, mask and default route on the interface: 0, or fail()'s status */
static int configure(struct net *n)
{
	struct p2_rtentry rt;
	struct p2_sockaddr_in any = { P2_AF_INET, 0, 0, { 0 } }, gw = { P2_AF_INET, 0, n->ack.router, { 0 } };
	long ret = ifreq_addr(n->fd, P2_SIOCSIFADDR, n->ifname, n->ack.yiaddr);

	if (!ret)
		ret = ifreq_addr(n->fd, P2_SIOCSIFNETMASK, n->ifname, n->ack.mask);
	if (ret)
		return fail_os("address", ret);
	if (!n->ack.router)
		return 0;
	memset(&rt, 0, sizeof(rt));
	memcpy(&rt.dst, &any, sizeof(any));
	memcpy(&rt.genmask, &any, sizeof(any));
	memcpy(&rt.gateway, &gw, sizeof(gw));
	rt.flags = P2_RTF_UP | P2_RTF_GATEWAY;
	rt.dev = (char *)n->ifname;
	ret = p2_ioctl(n->fd, P2_SIOCADDRT, &rt);
	if (ret && ret != -P2_EEXIST)
		return fail_os("route", ret);
	return 0;
}

/* the resolver file, whole: the lease's servers, or none once the lease is gone; 0 or negative */
static long write_resolv(const char *path, const struct dhcp_lease *l)
{
	char text[256];
	size_t len = l ? resolv_text(text, sizeof(text), l) : 0;
	long f = p2_open_mode(path, P2_O_WRONLY | P2_O_CREAT | P2_O_TRUNC | P2_O_NOFOLLOW, 0644);

	if (f < 0)
		return f;
	if (p2_write((int)f, text, len) != (long)len) {
		p2_close((int)f);
		return -1;
	}
	return p2_close((int)f);
}

/* one SNTP query to addr (network order), setting the clock: 0 when it answered (n->ntp the server, "!" after it when
 * the clock refused the time), -1 when it did not */
static int sntp_once(struct net *n, uint32_t addr)
{
	struct p2_sockaddr_in srv = { P2_AF_INET, 0, addr, { 0 } };
	uint8_t q[48], nonce[8], reply[48];
	uint32_t sec, usec;
	struct p2_timespec now = { 0, 0 }, set;
	struct p2_line l = { 0, { 0 } };
	long fd = p2_socket(P2_AF_INET, P2_SOCK_DGRAM, 0);
	int ok = 0, i;

	srv.port = p2_htons(123);
	if (fd < 0)
		return -1;
	/* a nonce the reply must echo, so a reply to an earlier request or a guess is not taken */
	if (p2_getrandom(nonce, sizeof nonce) != (long)sizeof nonce) {
		uint64_t mix = p2_now_us() ^ ((uint64_t)p2_getpid() << 32) ^ (uint64_t)(uintptr_t)nonce;

		for (i = 0; i < 8; i++) {
			mix ^= mix << 13; mix ^= mix >> 7; mix ^= mix << 17;
			nonce[i] = (uint8_t)(mix >> (i * 8 % 56));
		}
	}
	sntp_build(q, nonce);
	/* connected: only the server asked, from port 123, can answer */
	if (p2_connect((int)fd, &srv, sizeof srv) == 0 && p2_sendto((int)fd, q, sizeof(q), 0, 0, 0) == sizeof(q)) {
		uint64_t deadline = p2_now_ms() + 2000;

		for (;;) {
			struct p2_pollfd p = { (int)fd, P2_POLLIN, 0 };
			uint64_t t = p2_now_ms();
			long got;

			if (t >= deadline || p2_poll(&p, 1, (int)(deadline - t)) != 1)
				break;
			got = p2_recv((int)fd, reply, sizeof reply);
			if (got < 0 && got != -P2_EINTR)
				break;		/* refused: nothing listens there */
			if (got == sizeof reply && !sntp_parse(reply, sizeof reply, nonce, &sec, &usec)) {
				ok = 1;
				break;
			}
		}
	}
	p2_close((int)fd);
	if (!ok)
		return -1;
	p2_clock_gettime(P2_CLOCK_REALTIME, &now);
	set.sec = sec;
	set.nsec = (long long)usec * 1000;
	n->offset_ms = (set.sec - now.sec) * 1000 + (set.nsec - now.nsec) / 1000000;
	p2_l_ip(&l, addr);
	if (p2_clock_settime(P2_CLOCK_REALTIME, &set))
		p2_l_s(&l, "!");
	memcpy(n->ntp, l.b, l.n);
	n->ntp[l.n] = 0;
	return 0;
}

/*
 * The clock: the lease's NTP server, else its router; when neither answers (a home gateway often keeps no time
 * server), the public pool by name, through the resolver file just written. n->ntp names the server that answered,
 * or "none"
 */
static void clock_sync(struct net *n)
{
	uint32_t first = n->ack.nntp ? n->ack.ntp[0] : n->ack.router, pool;
	const char *why;

	if (first && !sntp_once(n, first))
		return;
	if (!p2_resolve(NETUP_NTP_POOL, &pool, &why) && !sntp_once(n, pool))
		return;
	strcpy(n->ntp, "none");
}

/* the lease's DNS servers, comma-separated, or "-" */
static void dns_list(struct p2_line *l, const struct dhcp_lease *d)
{
	unsigned int i;

	if (!d->ndns)
		p2_l_s(l, "-");
	for (i = 0; i < d->ndns; i++) {
		if (i)
			p2_l_s(l, ",");
		p2_l_ip(l, d->dns[i]);
	}
}

/* the state line, replaced whole (written aside, then renamed over) */
static void state(const struct net *n, const char *what)
{
	struct p2_line l = { 0, { 0 } };
	long f;

	p2_l_s(&l, "netup: pid=");
	p2_l_i(&l, p2_getpid());
	p2_l_s(&l, " state=");
	p2_l_s(&l, what);
	p2_l_s(&l, " ip=");
	p2_l_ip(&l, n->ack.yiaddr);
	p2_l_s(&l, " router=");
	p2_l_ip(&l, n->ack.router);
	p2_l_s(&l, " dns=");
	dns_list(&l, &n->ack);
	p2_l_s(&l, " lease_s=");
	p2_l_u(&l, n->ack.lease_s);
	p2_l_s(&l, " leases=");
	p2_l_u(&l, n->leases);
	p2_l_s(&l, " renewals=");
	p2_l_u(&l, n->renewals);
	p2_l_s(&l, " rebinds=");
	p2_l_u(&l, n->rebinds);
	p2_l_s(&l, " ntp=");
	p2_l_s(&l, n->ntp);
	p2_l_s(&l, " offset_ms=");
	p2_l_i(&l, n->offset_ms);
	p2_l_s(&l, "\n");
	f = p2_open_mode(NETUP_STATE ".new", P2_O_WRONLY | P2_O_CREAT | P2_O_TRUNC | P2_O_NOFOLLOW, 0644);
	if (f < 0)
		return;
	if (p2_write((int)f, l.b, l.n) == (long)l.n && !p2_close((int)f))
		p2_rename(NETUP_STATE ".new", NETUP_STATE);
	else
		p2_close((int)f);
}

/*
 * RENEWING then REBINDING (RFC 2131 4.4.5): a REQUEST from the bound address, to the server until T2 and to anyone
 * after, again at dhcp_retry_ms; 0 with the fresh lease in n->ack, -1 when the lease ran out, -2 on a NAK
 */
static int renew(struct net *n)
{
	uint32_t t1, t2, xid = new_xid(n);
	uint64_t at2, end, now;
	struct dhcp_lease fresh;
	uint8_t m[600];
	int got = -1, rebinding = 0;
	size_t len;

	dhcp_times(&n->ack, &t1, &t2);
	at2 = t2 == NETUP_LEASE_FOREVER ? U64_MAX : n->bound_ms + t2 * 1000ull;
	end = n->ack.lease_s == NETUP_LEASE_FOREVER ? U64_MAX : n->bound_ms + n->ack.lease_s * 1000ull;
	while (got == -1 && (now = p2_now_ms()) < end) {
		if (!rebinding && (now >= at2 || !n->ack.server)) {
			rebinding = 1;
			n->rebinds++;
		}
		state(n, rebinding ? "rebinding" : "renewing");
		len = dhcp_build_renew(m, sizeof(m), xid, n->mac, n->ack.yiaddr);
		send_dhcp(n, m, len, rebinding ? P2_INADDR_BROADCAST : n->ack.server);	/* a failed send waits like a lost one */
		got = await(n->fd, xid, DHCP_ACK, dhcp_retry_ms(now, rebinding ? end : at2), &fresh);
	}
	if (got)
		return got;
	if (!fresh.mask)
		fresh.mask = n->ack.mask;
	if (!fresh.router)
		fresh.router = n->ack.router;
	if (!fresh.ndns) {
		memcpy(fresh.dns, n->ack.dns, sizeof(fresh.dns));
		fresh.ndns = n->ack.ndns;
	}
	if (!fresh.lease_s)
		fresh.lease_s = n->ack.lease_s;
	if (fresh.yiaddr != n->ack.yiaddr) {	/* a server may move a bound client: configure the new address */
		n->ack = fresh;
		if (configure(n))
			return -1;
	}
	n->ack = fresh;
	n->bound_ms = p2_now_ms();
	n->renewals++;
	return 0;
}

/* -r: the lease kept for as long as the program runs (no return: a failed lease is tried again, backing off) */
static void __attribute__((noreturn)) resident(struct net *n)
{
	uint64_t next_clock = p2_now_ms() + DAY_MS;

	p2_signal(P2_SIGUSR1, on_usr1);
	state(n, "bound");
	for (;;) {
		uint32_t t1, t2;
		uint64_t at1, backoff;

		dhcp_times(&n->ack, &t1, &t2);
		at1 = t1 == NETUP_LEASE_FOREVER ? U64_MAX : n->bound_ms + t1 * 1000ull;
		while (!renew_now && p2_now_ms() < at1) {
			uint64_t now = p2_now_ms(), wake = at1 < next_clock ? at1 : next_clock;

			if (now >= next_clock) {
				clock_sync(n);
				next_clock = now + DAY_MS;
				state(n, "bound");
				continue;
			}
			nap(wake - now);
		}
		renew_now = 0;
		if (!renew(n)) {
			write_resolv(n->resolv, &n->ack);
			state(n, "bound");
			continue;
		}
		/* a NAK, or the lease's end: the address and its route go, the resolver empties, leasing starts over */
		ifreq_addr(n->fd, P2_SIOCSIFADDR, n->ifname, 0);
		write_resolv(n->resolv, 0);
		memset(&n->ack, 0, sizeof(n->ack));
		state(n, "init");
		for (backoff = 4000; lease(n) || configure(n); backoff = backoff < 64000 ? backoff * 2 : 64000)
			nap(backoff);
		n->leases++;
		write_resolv(n->resolv, &n->ack);
		state(n, "bound");
	}
}

int main(int argc, char **argv);
int main(int argc, char **argv)
{
	struct net n;
	struct p2_line l = { 0, { 0 } };
	uint64_t t0 = p2_now_ms(), dhcp_ms;
	int stay = 0, ret;
	long w;

	memset(&n, 0, sizeof(n));
	n.ifname = "wlan0";
	n.resolv = "/tmp/run/resolv.conf";
	n.fd = -1;
	strcpy(n.ntp, "-");
	if (argc > 1 && p2_streq(argv[1], "-r")) {
		stay = 1;
		argc--;
		argv++;
	}
	if (argc > 1)
		n.ifname = argv[1];
	if (argc > 2)
		n.resolv = argv[2];
	ret = net_open(&n);
	if (!ret)
		ret = lease(&n);
	if (!ret)
		ret = configure(&n);
	if (ret)
		return ret;
	dhcp_ms = p2_now_ms() - t0;
	n.leases = 1;
	w = write_resolv(n.resolv, &n.ack);
	if (w)
		return fail_os("resolv", w);
	clock_sync(&n);
	p2_l_s(&l, "netup: ip=");
	p2_l_ip(&l, n.ack.yiaddr);
	p2_l_s(&l, " mask=");
	p2_l_ip(&l, n.ack.mask);
	p2_l_s(&l, " router=");
	p2_l_ip(&l, n.ack.router);
	p2_l_s(&l, " dns=");
	dns_list(&l, &n.ack);
	p2_l_s(&l, " lease_s=");
	p2_l_u(&l, n.ack.lease_s);
	p2_l_s(&l, " dhcp_ms=");
	p2_l_u(&l, dhcp_ms);
	p2_l_s(&l, " ntp=");
	p2_l_s(&l, n.ntp);
	p2_l_s(&l, " offset_ms=");
	p2_l_i(&l, n.offset_ms);
	p2_l_s(&l, "\n");
	p2_l_out(&l, P2_STDOUT);
	if (stay)
		resident(&n);
	return 0;
}
