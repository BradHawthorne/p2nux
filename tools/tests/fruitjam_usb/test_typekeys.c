// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * Host test: typekeys' layout (userspace/shell-apps/typekeys_map.h) against the console's keymap
 * (fruitjam_hstx_keymap.c). A character typekeys types must come out of the console as that character: every
 * printable ASCII character has a key, \n arrives as Enter's CR (the tty's ICRNL makes it \n), \b as Backspace's DEL
 * (the tty's erase), and nothing else has a key.
 */
#include <stdio.h>
#include "fruitjam_hstx_keymap.h"
#include "typekeys_map.h"

static unsigned checks, failures;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(void)
{
	unsigned c;

	for (c = 0; c < 256; c++) {
		int shift;
		unsigned key = typekeys_key((unsigned char)c, &shift), n, want;
		u8 out[FJ_KEYMAP_MAX];
		int typed = (c >= 0x20 && c < 0x7f) || c == '\n' || c == '\t' || c == '\b' || c == 0x1b;

		CHECK(!!key == typed, "character %#x: key %u", c, key);
		if (!key)
			continue;
		n = fj_keymap_bytes(key, shift ? FJ_KEYMAP_SHIFT : 0, out);
		want = c == '\n' ? '\r' : c == '\b' ? 0x7f : c;
		CHECK(n == 1 && out[0] == want, "character %#x: key %u shift %d gives %u bytes, first %#x", c, key, shift, n,
		      n ? out[0] : 0);
	}
	printf("%u checks, %u failures\n", checks, failures);
	return failures ? 1 : 0;
}
