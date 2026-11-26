// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* The console's US keymap (fruitjam_hstx_keymap.h). */
#ifdef __KERNEL__
#include <linux/string.h>
#else
#include <string.h>
#endif
#include "fruitjam_hstx_keymap.h"

/* Key codes 0..KEY_SPACE (57), unshifted and shifted; 0 sends nothing. */
static const char plain[KEY_SPACE + 1] = {
	[KEY_ESC] = 0x1b,
	[KEY_1] = '1', [KEY_2] = '2', [KEY_3] = '3', [KEY_4] = '4', [KEY_5] = '5',
	[KEY_6] = '6', [KEY_7] = '7', [KEY_8] = '8', [KEY_9] = '9', [KEY_0] = '0',
	[KEY_MINUS] = '-', [KEY_EQUAL] = '=', [KEY_BACKSPACE] = 0x7f, [KEY_TAB] = '\t',
	[KEY_Q] = 'q', [KEY_W] = 'w', [KEY_E] = 'e', [KEY_R] = 'r', [KEY_T] = 't',
	[KEY_Y] = 'y', [KEY_U] = 'u', [KEY_I] = 'i', [KEY_O] = 'o', [KEY_P] = 'p',
	[KEY_LEFTBRACE] = '[', [KEY_RIGHTBRACE] = ']', [KEY_ENTER] = '\r',
	[KEY_A] = 'a', [KEY_S] = 's', [KEY_D] = 'd', [KEY_F] = 'f', [KEY_G] = 'g',
	[KEY_H] = 'h', [KEY_J] = 'j', [KEY_K] = 'k', [KEY_L] = 'l',
	[KEY_SEMICOLON] = ';', [KEY_APOSTROPHE] = '\'', [KEY_GRAVE] = '`', [KEY_BACKSLASH] = '\\',
	[KEY_Z] = 'z', [KEY_X] = 'x', [KEY_C] = 'c', [KEY_V] = 'v', [KEY_B] = 'b',
	[KEY_N] = 'n', [KEY_M] = 'm', [KEY_COMMA] = ',', [KEY_DOT] = '.', [KEY_SLASH] = '/',
	[KEY_KPASTERISK] = '*', [KEY_SPACE] = ' ',
};

static const char shifted[KEY_SPACE + 1] = {
	[KEY_ESC] = 0x1b,
	[KEY_1] = '!', [KEY_2] = '@', [KEY_3] = '#', [KEY_4] = '$', [KEY_5] = '%',
	[KEY_6] = '^', [KEY_7] = '&', [KEY_8] = '*', [KEY_9] = '(', [KEY_0] = ')',
	[KEY_MINUS] = '_', [KEY_EQUAL] = '+', [KEY_BACKSPACE] = 0x7f,
	[KEY_Q] = 'Q', [KEY_W] = 'W', [KEY_E] = 'E', [KEY_R] = 'R', [KEY_T] = 'T',
	[KEY_Y] = 'Y', [KEY_U] = 'U', [KEY_I] = 'I', [KEY_O] = 'O', [KEY_P] = 'P',
	[KEY_LEFTBRACE] = '{', [KEY_RIGHTBRACE] = '}', [KEY_ENTER] = '\r',
	[KEY_A] = 'A', [KEY_S] = 'S', [KEY_D] = 'D', [KEY_F] = 'F', [KEY_G] = 'G',
	[KEY_H] = 'H', [KEY_J] = 'J', [KEY_K] = 'K', [KEY_L] = 'L',
	[KEY_SEMICOLON] = ':', [KEY_APOSTROPHE] = '"', [KEY_GRAVE] = '~', [KEY_BACKSLASH] = '|',
	[KEY_Z] = 'Z', [KEY_X] = 'X', [KEY_C] = 'C', [KEY_V] = 'V', [KEY_B] = 'B',
	[KEY_N] = 'N', [KEY_M] = 'M', [KEY_COMMA] = '<', [KEY_DOT] = '>', [KEY_SLASH] = '?',
	[KEY_KPASTERISK] = '*', [KEY_SPACE] = ' ',
};

/* Keys that send a fixed sequence, whatever is held (Alt still prefixes ESC). */
static const struct {
	unsigned short code;
	const char *seq;
} sequences[] = {
	{ KEY_UP, "\033[A" }, { KEY_DOWN, "\033[B" }, { KEY_RIGHT, "\033[C" }, { KEY_LEFT, "\033[D" },
	{ KEY_HOME, "\033[H" }, { KEY_END, "\033[F" },
	{ KEY_INSERT, "\033[2~" }, { KEY_DELETE, "\033[3~" }, { KEY_PAGEUP, "\033[5~" }, { KEY_PAGEDOWN, "\033[6~" },
	{ KEY_F1, "\033OP" }, { KEY_F2, "\033OQ" }, { KEY_F3, "\033OR" }, { KEY_F4, "\033OS" },
	{ KEY_F5, "\033[15~" }, { KEY_F6, "\033[17~" }, { KEY_F7, "\033[18~" }, { KEY_F8, "\033[19~" },
	{ KEY_F9, "\033[20~" }, { KEY_F10, "\033[21~" }, { KEY_F11, "\033[23~" }, { KEY_F12, "\033[24~" },
	{ KEY_KPENTER, "\r" }, { KEY_KPSLASH, "/" }, { KEY_KPMINUS, "-" }, { KEY_KPPLUS, "+" }, { KEY_KPDOT, "." },
	{ KEY_KP0, "0" }, { KEY_KP1, "1" }, { KEY_KP2, "2" }, { KEY_KP3, "3" }, { KEY_KP4, "4" },
	{ KEY_KP5, "5" }, { KEY_KP6, "6" }, { KEY_KP7, "7" }, { KEY_KP8, "8" }, { KEY_KP9, "9" },
};

unsigned int fj_keymap_modifier(unsigned int code)
{
	switch (code) {
	case KEY_LEFTSHIFT:
	case KEY_RIGHTSHIFT:
		return FJ_KEYMAP_SHIFT;
	case KEY_LEFTCTRL:
	case KEY_RIGHTCTRL:
		return FJ_KEYMAP_CTRL;
	case KEY_LEFTALT:
	case KEY_RIGHTALT:
		return FJ_KEYMAP_ALT;
	default:
		return 0;
	}
}

static int is_letter(char c)
{
	return c >= 'a' && c <= 'z';
}

/* The control code Ctrl gives this key, or -1 when Ctrl leaves it as it is. */
static int control(unsigned int code, char c)
{
	if (is_letter(c))
		return c & 0x1f;
	switch (code) {
	case KEY_LEFTBRACE:
		return 0x1b;
	case KEY_BACKSLASH:
		return 0x1c;
	case KEY_RIGHTBRACE:
		return 0x1d;
	case KEY_6:
		return 0x1e;
	case KEY_MINUS:
		return 0x1f;
	case KEY_2:
	case KEY_SPACE:
		return 0;
	default:
		return -1;
	}
}

unsigned int fj_keymap_bytes(unsigned int code, unsigned int mods, u8 out[FJ_KEYMAP_MAX])
{
	unsigned int n = 0, i;
	int c = -1;

	if (code <= KEY_SPACE && plain[code]) {
		int shift = (mods & FJ_KEYMAP_SHIFT) != 0;

		if ((mods & FJ_KEYMAP_CAPS) && is_letter(plain[code]))
			shift = !shift;
		if (code == KEY_TAB && shift) {
			if (mods & FJ_KEYMAP_ALT)
				out[n++] = 0x1b;
			memcpy(out + n, "\033[Z", 3);
			return n + 3;
		}
		c = (unsigned char)(shift ? shifted[code] : plain[code]);
		if (mods & FJ_KEYMAP_CTRL) {
			int k = control(code, plain[code]);

			if (k >= 0)
				c = k;
		}
	}
	if (c >= 0) {
		if (mods & FJ_KEYMAP_ALT)
			out[n++] = 0x1b;
		out[n++] = (u8)c;
		return n;
	}
	for (i = 0; i < sizeof(sequences) / sizeof(sequences[0]); i++) {
		if (sequences[i].code == code) {
			size_t len = strlen(sequences[i].seq);

			if (mods & FJ_KEYMAP_ALT)
				out[n++] = 0x1b;
			memcpy(out + n, sequences[i].seq, len);
			return n + (unsigned int)len;
		}
	}
	return 0;
}
