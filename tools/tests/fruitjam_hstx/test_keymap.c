// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* Host tests for the console's keymap (fruitjam_hstx_keymap.c). */
#include <stdio.h>
#include <string.h>
#include "fruitjam_hstx_keymap.h"

static int fails, checks;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* The key gives exactly `want` (len bytes). */
static void expect(unsigned int code, unsigned int mods, const char *want, unsigned int len)
{
	u8 out[FJ_KEYMAP_MAX + 4];
	unsigned int n;

	memset(out, 0xaa, sizeof(out));
	n = fj_keymap_bytes(code, mods, out);
	CHECK(n == len && !memcmp(out, want, len), "key %u mods %#x: %u bytes, want %u", code, mods, n, len);
	CHECK(n <= FJ_KEYMAP_MAX, "key %u mods %#x: %u bytes, over the maximum", code, mods, n);
	CHECK(out[FJ_KEYMAP_MAX] == 0xaa, "key %u mods %#x wrote past the maximum", code, mods);
}

#define E(code, mods, s) expect(code, mods, s, sizeof(s) - 1)

int main(void)
{
	static const unsigned int letters[26] = {
		KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G, KEY_H, KEY_I, KEY_J, KEY_K, KEY_L, KEY_M,
		KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R, KEY_S, KEY_T, KEY_U, KEY_V, KEY_W, KEY_X, KEY_Y, KEY_Z,
	};
	static const unsigned int digits[10] = { KEY_0, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9 };
	const char *shifted_digits = ")!@#$%^&*(";
	unsigned int i, code;

	/* Every letter, in every case and with Ctrl, from the alphabet itself rather than the table. */
	for (i = 0; i < 26; i++) {
		char lo[2] = { (char)('a' + i) }, up[2] = { (char)('A' + i) }, ctl[2] = { (char)(i + 1) };
		char alt[3] = { 0x1b, (char)('a' + i) };

		expect(letters[i], 0, lo, 1);
		expect(letters[i], FJ_KEYMAP_SHIFT, up, 1);
		expect(letters[i], FJ_KEYMAP_CAPS, up, 1);
		expect(letters[i], FJ_KEYMAP_CAPS | FJ_KEYMAP_SHIFT, lo, 1);
		expect(letters[i], FJ_KEYMAP_CTRL, ctl, 1);
		expect(letters[i], FJ_KEYMAP_CTRL | FJ_KEYMAP_SHIFT, ctl, 1);
		expect(letters[i], FJ_KEYMAP_ALT, alt, 2);
	}
	for (i = 0; i < 10; i++) {
		char d[2] = { (char)('0' + i) }, s[2] = { shifted_digits[i] };

		expect(digits[i], 0, d, 1);
		expect(digits[i], FJ_KEYMAP_SHIFT, s, 1);
		expect(digits[i], FJ_KEYMAP_CAPS, d, 1);	/* Caps Lock is letters only */
	}
	E(KEY_MINUS, 0, "-");
	E(KEY_MINUS, FJ_KEYMAP_SHIFT, "_");
	E(KEY_EQUAL, FJ_KEYMAP_SHIFT, "+");
	E(KEY_LEFTBRACE, FJ_KEYMAP_SHIFT, "{");
	E(KEY_BACKSLASH, FJ_KEYMAP_SHIFT, "|");
	E(KEY_SEMICOLON, FJ_KEYMAP_SHIFT, ":");
	E(KEY_APOSTROPHE, 0, "'");
	E(KEY_APOSTROPHE, FJ_KEYMAP_SHIFT, "\"");
	E(KEY_GRAVE, FJ_KEYMAP_SHIFT, "~");
	E(KEY_COMMA, FJ_KEYMAP_SHIFT, "<");
	E(KEY_DOT, FJ_KEYMAP_SHIFT, ">");
	E(KEY_SLASH, FJ_KEYMAP_SHIFT, "?");
	E(KEY_SLASH, FJ_KEYMAP_CAPS, "/");

	E(KEY_ENTER, 0, "\r");
	E(KEY_KPENTER, 0, "\r");
	E(KEY_BACKSPACE, 0, "\x7f");
	E(KEY_ESC, 0, "\x1b");
	E(KEY_ESC, FJ_KEYMAP_CTRL, "\x1b");
	E(KEY_TAB, 0, "\t");
	E(KEY_TAB, FJ_KEYMAP_SHIFT, "\x1b[Z");
	E(KEY_TAB, FJ_KEYMAP_SHIFT | FJ_KEYMAP_ALT, "\x1b\x1b[Z");
	E(KEY_SPACE, 0, " ");
	expect(KEY_SPACE, FJ_KEYMAP_CTRL, "\0", 1);
	expect(KEY_2, FJ_KEYMAP_CTRL, "\0", 1);
	E(KEY_LEFTBRACE, FJ_KEYMAP_CTRL, "\x1b");
	E(KEY_BACKSLASH, FJ_KEYMAP_CTRL, "\x1c");
	E(KEY_RIGHTBRACE, FJ_KEYMAP_CTRL, "\x1d");
	E(KEY_6, FJ_KEYMAP_CTRL, "\x1e");
	E(KEY_MINUS, FJ_KEYMAP_CTRL, "\x1f");
	E(KEY_1, FJ_KEYMAP_CTRL, "1");		/* no control code: the key as it is */

	E(KEY_UP, 0, "\x1b[A");
	E(KEY_DOWN, FJ_KEYMAP_SHIFT, "\x1b[B");
	E(KEY_RIGHT, FJ_KEYMAP_CTRL, "\x1b[C");
	E(KEY_LEFT, FJ_KEYMAP_ALT, "\x1b\x1b[D");
	E(KEY_HOME, 0, "\x1b[H");
	E(KEY_END, 0, "\x1b[F");
	E(KEY_INSERT, 0, "\x1b[2~");
	E(KEY_DELETE, 0, "\x1b[3~");
	E(KEY_PAGEUP, 0, "\x1b[5~");
	E(KEY_PAGEDOWN, 0, "\x1b[6~");
	E(KEY_F1, 0, "\x1bOP");
	E(KEY_F4, 0, "\x1bOS");
	E(KEY_F5, 0, "\x1b[15~");
	E(KEY_F10, 0, "\x1b[21~");
	E(KEY_F11, 0, "\x1b[23~");
	E(KEY_F12, FJ_KEYMAP_ALT, "\x1b\x1b[24~");
	E(KEY_KP7, 0, "7");
	E(KEY_KPDOT, 0, ".");
	E(KEY_KPASTERISK, 0, "*");
	E(KEY_KPPLUS, 0, "+");

	/* Modifiers send nothing, and are named as modifiers. */
	E(KEY_LEFTSHIFT, 0, "");
	E(KEY_RIGHTCTRL, 0, "");
	E(KEY_LEFTALT, 0, "");
	E(KEY_CAPSLOCK, 0, "");
	E(KEY_LEFTMETA, 0, "");
	CHECK(fj_keymap_modifier(KEY_LEFTSHIFT) == FJ_KEYMAP_SHIFT && fj_keymap_modifier(KEY_RIGHTSHIFT) == FJ_KEYMAP_SHIFT,
	      "shift");
	CHECK(fj_keymap_modifier(KEY_LEFTCTRL) == FJ_KEYMAP_CTRL && fj_keymap_modifier(KEY_RIGHTCTRL) == FJ_KEYMAP_CTRL,
	      "ctrl");
	CHECK(fj_keymap_modifier(KEY_LEFTALT) == FJ_KEYMAP_ALT && fj_keymap_modifier(KEY_RIGHTALT) == FJ_KEYMAP_ALT, "alt");
	CHECK(fj_keymap_modifier(KEY_CAPSLOCK) == 0 && fj_keymap_modifier(KEY_A) == 0, "not modifiers");

	/* No key code, with any modifiers, writes past the maximum or sends a sequence without a reason. */
	for (code = 0; code < KEY_MAX; code++) {
		unsigned int mods;

		for (mods = 0; mods < 16; mods++) {
			u8 out[FJ_KEYMAP_MAX + 4];
			unsigned int n;

			memset(out, 0xaa, sizeof(out));
			n = fj_keymap_bytes(code, mods, out);
			if (n > FJ_KEYMAP_MAX || out[FJ_KEYMAP_MAX] != 0xaa) {
				CHECK(0, "key %u mods %#x: %u bytes", code, mods, n);
				break;
			}
		}
	}
	CHECK(fj_keymap_bytes(KEY_RESERVED, 0, (u8[FJ_KEYMAP_MAX]){ 0 }) == 0, "KEY_RESERVED sends nothing");

	printf("%d checks, %d failures\n", checks, fails);
	return fails ? 1 : 0;
}
