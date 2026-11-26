// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * Host tests: HID usages as key codes (fruitjam_usb_keycode.c), and the path a key takes to the console: usage, key
 * code, then the console's keymap (fruitjam_hstx_keymap.c). The path is checked against an independent model of the
 * keyboard's US layout written from the HID usage order, so the two tables are not checked against themselves.
 */
#include <stdio.h>
#include <string.h>
#include "fruitjam_hstx_keymap.h"
#include "fruitjam_usb_keycode.h"

static unsigned checks, failures;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* The US layout in HID usage order (usages 0x04..0x38), unshifted and shifted; ' ' at 0x32 has no key here. */
static const char model_plain[] = "abcdefghijklmnopqrstuvwxyz1234567890\r\x1b\x7f\t -=[]\\\\;'`,./";
static const char model_shift[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ!@#$%^&*()\r\x1b\x7f\t _+{}||:\"~<>?";

int main(void)
{
	unsigned int u, v, seen[KEY_CNT] = { 0 };

	/* Distinct key codes, except the two backslash usages; none out of range. */
	for (u = 0; u < 256; u++) {
		unsigned int k = fj_usb_keycode(u);

		CHECK(k < KEY_CNT, "usage %#x: key %u out of range", u, k);
		if (k && k < KEY_CNT)
			seen[k]++;
	}
	for (v = 1; v < KEY_CNT; v++)
		CHECK(seen[v] <= (v == KEY_BACKSLASH ? 2u : 1u), "key %u from %u usages", v, seen[v]);
	CHECK(fj_usb_keycode(0) == 0 && fj_usb_keycode(1) == 0 && fj_usb_keycode(2) == 0 && fj_usb_keycode(3) == 0,
	      "no key for no event, rollover, POST fail, undefined");
	CHECK(fj_usb_keycode(256) == 0 && fj_usb_keycode(~0u) == 0, "out of range usages have no key");

	/* Modifier usages 0xe0..0xe7 are the boot report's modifier bits in order. */
	CHECK(fj_usb_keycode(0xe0) == KEY_LEFTCTRL && fj_usb_keycode(0xe1) == KEY_LEFTSHIFT &&
	      fj_usb_keycode(0xe2) == KEY_LEFTALT && fj_usb_keycode(0xe3) == KEY_LEFTMETA &&
	      fj_usb_keycode(0xe4) == KEY_RIGHTCTRL && fj_usb_keycode(0xe5) == KEY_RIGHTSHIFT &&
	      fj_usb_keycode(0xe6) == KEY_RIGHTALT && fj_usb_keycode(0xe7) == KEY_RIGHTMETA, "modifiers");

	/* Usage to console bytes against the model, plain, shifted and with Caps Lock. */
	for (u = 0x04; u <= 0x38; u++) {
		char p = model_plain[u - 0x04], s = model_shift[u - 0x04];
		unsigned int k = fj_usb_keycode(u);
		u8 out[FJ_KEYMAP_MAX];
		unsigned int n;

		n = fj_keymap_bytes(k, 0, out);
		CHECK(n == 1 && out[0] == (u8)p, "usage %#x: %u bytes, first %#x, want %#x", u, n, n ? out[0] : 0, (u8)p);
		n = fj_keymap_bytes(k, FJ_KEYMAP_SHIFT, out);
		if (u == 0x2b)	/* Shift+Tab is back-tab */
			CHECK(n == 3 && !memcmp(out, "\x1b[Z", 3), "shift+tab");
		else
			CHECK(n == 1 && out[0] == (u8)s, "usage %#x shifted: %u bytes, first %#x, want %#x", u, n,
			      n ? out[0] : 0, (u8)s);
		n = fj_keymap_bytes(k, FJ_KEYMAP_CAPS, out);
		CHECK(n == 1 && out[0] == (u8)(u <= 0x1d ? s : p), "usage %#x with caps lock", u);
	}

	/* The navigation keys reach their sequences. */
	{
		static const struct { unsigned int usage; const char *seq; } nav[] = {
			{ 0x52, "\x1b[A" }, { 0x51, "\x1b[B" }, { 0x4f, "\x1b[C" }, { 0x50, "\x1b[D" },
			{ 0x4a, "\x1b[H" }, { 0x4d, "\x1b[F" }, { 0x49, "\x1b[2~" }, { 0x4c, "\x1b[3~" },
			{ 0x4b, "\x1b[5~" }, { 0x4e, "\x1b[6~" }, { 0x3a, "\x1bOP" }, { 0x45, "\x1b[24~" },
			{ 0x58, "\r" }, { 0x62, "0" }, { 0x59, "1" }, { 0x61, "9" },
		};
		for (v = 0; v < sizeof(nav) / sizeof(nav[0]); v++) {
			u8 out[FJ_KEYMAP_MAX];
			unsigned int n = fj_keymap_bytes(fj_usb_keycode(nav[v].usage), 0, out);

			CHECK(n == strlen(nav[v].seq) && !memcmp(out, nav[v].seq, n), "usage %#x", nav[v].usage);
		}
	}

	printf("%u checks, %u failures\n", checks, failures);
	return failures ? 1 : 0;
}
