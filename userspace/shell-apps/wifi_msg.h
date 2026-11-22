/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * The `wifi` tool's messages, c6-nic's station commands (kernel layer 09's /dev/c6ctl): the CMD payloads it writes,
 * the REPLY and EVENT payloads it reads back, and its credentials file. Pure: no I/O. Host-tested by
 * tests/test_net.py's WifiMessages.
 *
 * The credentials file (/etc/wifi/psk, root's, mode 0600) is the SSID on its first line, the passphrase on its second
 * (empty for an open network) and, optionally, the floor on its third: any, wpa2 or wpa3 (wpa2 when absent).
 */
#ifndef WIFI_MSG_H
#define WIFI_MSG_H
#include <stddef.h>
#include <stdint.h>
#include "tinymem.h"

enum { WIFI_OP_SCAN = 1, WIFI_OP_JOIN, WIFI_OP_LEAVE, WIFI_OP_STATUS };
enum { WIFI_EV_LINK_UP = 1, WIFI_EV_LINK_DOWN, WIFI_EV_SCAN_ENTRY, WIFI_EV_SCAN_DONE };
enum { WIFI_AUTH_ANY, WIFI_AUTH_WPA2, WIFI_AUTH_WPA3 };

struct wifi_creds {
	char ssid[33], psk[64];
	uint8_t ssid_len, psk_len, auth_min;
};

/* the credentials file's text (n bytes): 0, or -1 when it breaks the rules above */
static inline int wifi_creds_parse(const char *t, size_t n, struct wifi_creds *c)
{
	const char *line[3] = { 0 };
	size_t len[3] = { 0 }, i, k = 0, start = 0;

	memset(c, 0, sizeof(*c));
	for (i = 0; i <= n && k < 3; i++) {
		if (i == n || t[i] == '\n') {
			if (i == n && i == start)
				break;
			line[k] = t + start;
			len[k++] = i - start - (i > start && t[i - 1] == '\r');
			start = i + 1;
		}
	}
	if (k < 2 || len[0] < 1 || len[0] > 32 || len[1] > 63 || (len[1] && len[1] < 8))
		return -1;
	for (i = start; i < n; i++)		/* nothing after the third line but blank ones */
		if (t[i] != '\n' && t[i] != '\r')
			return -1;
	memcpy(c->ssid, line[0], len[0]);
	c->ssid_len = (uint8_t)len[0];
	memcpy(c->psk, line[1], len[1]);
	c->psk_len = (uint8_t)len[1];
	c->auth_min = WIFI_AUTH_WPA2;
	if (k == 3 && len[2]) {
		if (len[2] == 3 && !memcmp(line[2], "any", 3))
			c->auth_min = WIFI_AUTH_ANY;
		else if (len[2] == 4 && !memcmp(line[2], "wpa2", 4))
			c->auth_min = WIFI_AUTH_WPA2;
		else if (len[2] == 4 && !memcmp(line[2], "wpa3", 4))
			c->auth_min = WIFI_AUTH_WPA3;
		else
			return -1;
	}
	return 0;
}

/* a CMD payload with no fields (SCAN, LEAVE, STATUS): its length */
static inline size_t wifi_cmd_simple(uint8_t *out, uint8_t op, uint8_t tag)
{
	out[0] = op;
	out[1] = tag;
	return 2;
}

/* JOIN's payload: its length, or 0 when it does not fit cap */
static inline size_t wifi_cmd_join(uint8_t *out, size_t cap, uint8_t tag, const struct wifi_creds *c)
{
	size_t n = 2 + 1 + c->ssid_len + 1 + c->psk_len + 1;

	if (n > cap)
		return 0;
	out[0] = WIFI_OP_JOIN;
	out[1] = tag;
	out[2] = c->ssid_len;
	memcpy(out + 3, c->ssid, c->ssid_len);
	out[3 + c->ssid_len] = c->psk_len;
	memcpy(out + 4 + c->ssid_len, c->psk, c->psk_len);
	out[4 + c->ssid_len + c->psk_len] = c->auth_min;
	return n;
}

/* the C6's answers, as the control device hands them over: one payload, with its frame type first */
#define WIFI_TYPE_REPLY	0x21
#define WIFI_TYPE_EVENT	0x22

struct wifi_reply {
	uint8_t op, tag;
	int16_t status;
	const uint8_t *fields;
	size_t n;
};

/* a REPLY's payload: 0, or -1 when shorter than its four bytes */
static inline int wifi_reply_parse(const uint8_t *p, size_t n, struct wifi_reply *r)
{
	if (n < 4)
		return -1;
	r->op = p[0];
	r->tag = p[1];
	r->status = (int16_t)(p[2] | p[3] << 8);
	r->fields = p + 4;
	r->n = n - 4;
	return 0;
}

/*
 * A LINK_DOWN's reason (ESP-IDF v5.5.1's wifi_err_reason_t) as the word a person acts on: no-ap (no network by that
 * name in range), security (the network is there, below the file's floor or with no cipher in common), signal (too
 * weak), key (the passphrase refused, or the handshake it gates lost: WPA2 cannot tell the two apart), lost (the
 * access point fell silent: rebooted, or out of range), dropped (the access point sent the station away), left (this
 * side's own leave), none (no loss yet: STATUS's reason 0), other.
 */
static inline const char *wifi_reason_why(unsigned int reason)
{
	switch (reason) {
	case 0:
		return "none";
	case 201:
		return "no-ap";
	case 210: case 211: case 18: case 19: case 20: case 24: case 29:
		return "security";
	case 212:
		return "signal";
	case 2: case 14: case 15: case 16: case 23: case 202: case 204:
		return "key";
	case 200: case 34: case 39: case 206:
		return "lost";
	case 3: case 4: case 5: case 46: case 47:
		return "dropped";
	case 8: case 36:
		return "left";
	default:
		return "other";
	}
}

/* a BSSID as six two-digit hex numbers joined by colons, into out (18 bytes) */
static inline void wifi_bssid(char *out, const uint8_t *b)
{
	static const char hex[] = "0123456789abcdef";
	int i;

	for (i = 0; i < 6; i++) {
		out[3 * i] = hex[b[i] >> 4];
		out[3 * i + 1] = hex[b[i] & 15];
		out[3 * i + 2] = i < 5 ? ':' : 0;
	}
}

#endif
