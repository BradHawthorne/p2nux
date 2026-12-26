// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * wifi: the station's commands, through /dev/c6ctl (kernel layer 09, with c6-nic on the C6).
 *
 *   wifi scan     the access points in range, one `wifi ap:` line each, then `wifi scan: count=N`
 *   wifi join [FILE]  the network in FILE (/etc/wifi/psk by default; root's, mode 0600): `wifi join: up ...` or
 *                 `wifi join: down reason=N why=WORD` (wifi_msg.h names the reasons), each with ms, the time since
 *                 the JOIN
 *   wifi leave    the link dropped (and the C6's copy of the passphrase with it)
 *   wifi status   the link, its signal, channel, access point and authentication; the last loss's reason, and the
 *                 losses since boot (the C6 joins a lost link again by itself until a leave)
 *
 * One line of key=value per answer, for people and probes alike. The passphrase is read, sent in one JOIN, and wiped;
 * it is never printed. A command the C6 does not answer within its bound ends with `timeout` and status 2.
 */
#include "tinynet.h"
#include "wifi_msg.h"

#define CTL	"/dev/c6ctl"
#define CREDS	"/etc/wifi/psk"

/* the next REPLY or EVENT within until (ms): its length (type first), 0 at the bound, negative on an error */
static long next(int fd, uint8_t *b, size_t cap, uint64_t until)
{
	for (;;) {
		struct p2_pollfd p = { fd, P2_POLLIN, 0 };
		uint64_t now = p2_now_ms();
		long r;

		if (now >= until)
			return 0;
		r = p2_poll(&p, 1, (int)(until - now));
		if (r == -P2_EINTR)
			continue;
		if (r <= 0)
			return r;
		return p2_read(fd, b, cap);
	}
}

static void wipe(void *p, size_t n)
{
	volatile uint8_t *v = p;

	while (n--)
		*v++ = 0;
}

/* the credentials, refused unless the file is root's and no one else may read it */
static int load_creds(const char *path, struct wifi_creds *c)
{
	char t[160];
	struct p2_stat st;
	long n, fd = p2_open(path, P2_O_RDONLY | P2_O_NOFOLLOW);
	int ret = -1;

	if (fd < 0 || p2_fstat((int)fd, &st) || st.uid != 0 || (st.mode & 077)) {
		p2_puts(P2_STDERR, "wifi: ");
		p2_puts(P2_STDERR, path);
		p2_puts(P2_STDERR, " must exist, be root's and mode 0600\n");
		if (fd >= 0)
			p2_close((int)fd);
		return -1;
	}
	n = p2_read((int)fd, t, sizeof(t));
	p2_close((int)fd);
	if (n > 0 && (size_t)n < sizeof(t))
		ret = wifi_creds_parse(t, (size_t)n, c);
	wipe(t, sizeof(t));
	if (ret) {
		p2_puts(P2_STDERR, "wifi: ");
		p2_puts(P2_STDERR, path);
		p2_puts(P2_STDERR, ": the SSID (1-32), the passphrase (8-63, or empty), then any, wpa2 or wpa3\n");
	}
	return ret;
}

static void kv(struct p2_line *l, const char *key, int64_t v)
{
	p2_l_s(l, key);
	p2_l_i(l, v);
}

static void bssid(struct p2_line *l, const uint8_t *b)
{
	char s[18];

	wifi_bssid(s, b);
	p2_l_s(l, " bssid=");
	p2_l_s(l, s);
}

/* an EVENT's line; a join's carry ms, the time since the JOIN was written */
static void print_event(const uint8_t *e, size_t n, uint64_t ms)
{
	struct p2_line l = { 0, { 0 } };

	if (n >= 10 && e[0] == WIFI_EV_LINK_UP) {
		p2_l_s(&l, "wifi join: up");
		bssid(&l, e + 1);
		kv(&l, " channel=", e[7]);
		kv(&l, " rssi=", (int8_t)e[8]);
		kv(&l, " auth=", e[9]);
		kv(&l, " ms=", (int64_t)ms);
	} else if (n >= 3 && e[0] == WIFI_EV_LINK_DOWN) {
		kv(&l, "wifi join: down reason=", e[1] | e[2] << 8);
		p2_l_s(&l, " why=");
		p2_l_s(&l, wifi_reason_why((unsigned)(e[1] | e[2] << 8)));
		kv(&l, " ms=", (int64_t)ms);
	} else if (n >= 11 && e[0] == WIFI_EV_SCAN_ENTRY && n >= 11u + e[10]) {
		p2_l_s(&l, "wifi ap:");
		bssid(&l, e + 1);
		kv(&l, " channel=", e[7]);
		kv(&l, " rssi=", (int8_t)e[8]);
		kv(&l, " auth=", e[9]);
		p2_l_s(&l, " ssid=");
		/* an SSID is whatever a nearby access point broadcasts: control bytes (below 0x20, and 0x7f) print as '?',
		 * so it cannot send escape sequences to the terminal */
		{
			char ssid[32];
			unsigned k, len = e[10] < sizeof(ssid) ? e[10] : sizeof(ssid);

			for (k = 0; k < len; k++)
				ssid[k] = (e[11 + k] < 0x20 || e[11 + k] == 0x7f) ? '?' : (char)e[11 + k];
			p2_l_mem(&l, ssid, len);
		}
	} else if (n >= 3 && e[0] == WIFI_EV_SCAN_DONE) {
		kv(&l, "wifi scan: count=", e[1] | e[2] << 8);
	} else {
		return;
	}
	p2_l_s(&l, "\n");
	p2_l_out(&l, P2_STDOUT);
}

static int say(const char *op, const char *what, int status)
{
	struct p2_line l = { 0, { 0 } };

	p2_l_s(&l, "wifi ");
	p2_l_s(&l, op);
	p2_l_s(&l, ": ");
	p2_l_s(&l, what);
	p2_l_s(&l, "\n");
	p2_l_out(&l, P2_STDOUT);
	return status;
}

int main(int argc, char **argv);
int main(int argc, char **argv)
{
	static const struct { const char *name; uint8_t op; unsigned int seconds; } ops[] = {
		{ "scan", WIFI_OP_SCAN, 15 }, { "join", WIFI_OP_JOIN, 30 }, { "leave", WIFI_OP_LEAVE, 5 },
		{ "status", WIFI_OP_STATUS, 5 },
	};
	uint8_t cmd[128], in[256];
	struct wifi_creds c;
	struct wifi_reply r;
	uint8_t tag = (uint8_t)p2_getpid();
	unsigned int i;
	uint64_t start, until;
	size_t n;
	long fd;
	int replied = 0;

	for (i = 0; argc >= 2 && i < sizeof(ops) / sizeof(ops[0]) && !p2_streq(argv[1], ops[i].name); i++)
		;
	if (argc < 2 || i == sizeof(ops) / sizeof(ops[0]) || argc > 2 + (ops[i].op == WIFI_OP_JOIN)) {
		p2_puts(P2_STDERR, "usage: wifi scan|join [FILE]|leave|status\n");
		return 64;
	}
	if (ops[i].op == WIFI_OP_JOIN) {
		if (load_creds(argc > 2 ? argv[2] : CREDS, &c))
			return 1;
		n = wifi_cmd_join(cmd, sizeof(cmd), tag, &c);
		wipe(&c, sizeof(c));
	} else {
		n = wifi_cmd_simple(cmd, ops[i].op, tag);
	}
	fd = p2_open(CTL, P2_O_RDWR);
	if (fd < 0) {
		struct p2_line l = { 0, { 0 } };

		p2_l_s(&l, "wifi: " CTL ": errno ");
		p2_l_i(&l, -fd);
		p2_l_s(&l, "\n");
		p2_l_out(&l, P2_STDERR);
		wipe(cmd, sizeof(cmd));
		return 1;
	}
	if (p2_write((int)fd, cmd, n) != (long)n) {
		p2_puts(P2_STDERR, "wifi: write failed\n");
		wipe(cmd, sizeof(cmd));
		return 1;
	}
	wipe(cmd, sizeof(cmd));
	start = p2_now_ms();
	until = start + 1000u * ops[i].seconds;
	for (;;) {
		long got = next((int)fd, in, sizeof(in), until);

		if (got <= 0)
			return say(ops[i].name, got ? "error" : "timeout", 2);
		if (in[0] == WIFI_TYPE_REPLY && !wifi_reply_parse(in + 1, (size_t)got - 1, &r) && r.tag == tag) {
			replied = 1;
			if (r.status) {
				struct p2_line l = { 0, { 0 } };

				p2_l_s(&l, "wifi ");
				p2_l_s(&l, ops[i].name);
				kv(&l, ": status=", r.status);
				p2_l_s(&l, "\n");
				p2_l_out(&l, P2_STDOUT);
				return 1;
			}
			if (ops[i].op == WIFI_OP_STATUS && r.n >= 10) {
				struct p2_line l = { 0, { 0 } };

				kv(&l, "wifi status: link=", r.fields[0]);
				kv(&l, " rssi=", (int8_t)r.fields[1]);
				kv(&l, " channel=", r.fields[2]);
				bssid(&l, r.fields + 3);
				kv(&l, " auth=", r.fields[9]);
				if (r.n >= 14) {	/* the last loss's reason, and how many times a link that was up dropped */
					kv(&l, " reason=", r.fields[10] | r.fields[11] << 8);
					p2_l_s(&l, " why=");
					p2_l_s(&l, wifi_reason_why((unsigned)(r.fields[10] | r.fields[11] << 8)));
					kv(&l, " losses=", r.fields[12] | r.fields[13] << 8);
				}
				p2_l_s(&l, "\n");
				p2_l_out(&l, P2_STDOUT);
				return 0;
			}
			if (ops[i].op == WIFI_OP_LEAVE)
				return say("leave", "ok", 0);
		} else if (in[0] == WIFI_TYPE_EVENT && replied) {
			/* a JOIN over a live link drops it first: that LINK_DOWN (reason 8, left) is not the join's answer */
			if (ops[i].op == WIFI_OP_JOIN && in[1] == WIFI_EV_LINK_DOWN && got >= 4 && (in[2] | in[3] << 8) == 8)
				continue;
			print_event(in + 1, (size_t)got - 1, p2_now_ms() - start);
			if ((ops[i].op == WIFI_OP_JOIN && (in[1] == WIFI_EV_LINK_UP || in[1] == WIFI_EV_LINK_DOWN)) ||
			    (ops[i].op == WIFI_OP_SCAN && in[1] == WIFI_EV_SCAN_DONE))
				return in[1] == WIFI_EV_LINK_DOWN;
		}
	}
}
