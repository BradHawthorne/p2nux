/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/* typekeys' US layout: the key and Shift that type an ASCII character, the inverse of the console's keymap. */
#ifndef P2_TYPEKEYS_MAP_H
#define P2_TYPEKEYS_MAP_H
#include <linux/input-event-codes.h>

/* The key for c, and *shift set when Shift is held for it; 0 when no key types c. */
static inline unsigned typekeys_key(unsigned char c, int *shift)
{
    static const char plain[] = "1234567890-=qwertyuiop[]asdfghjkl;'`\\zxcvbnm,./";
    static const char shifted[] = "!@#$%^&*()_+QWERTYUIOP{}ASDFGHJKL:\"~|ZXCVBNM<>?";
    static const unsigned char keys[] = {
        KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9, KEY_0, KEY_MINUS, KEY_EQUAL,
        KEY_Q, KEY_W, KEY_E, KEY_R, KEY_T, KEY_Y, KEY_U, KEY_I, KEY_O, KEY_P, KEY_LEFTBRACE, KEY_RIGHTBRACE,
        KEY_A, KEY_S, KEY_D, KEY_F, KEY_G, KEY_H, KEY_J, KEY_K, KEY_L, KEY_SEMICOLON, KEY_APOSTROPHE, KEY_GRAVE,
        KEY_BACKSLASH, KEY_Z, KEY_X, KEY_C, KEY_V, KEY_B, KEY_N, KEY_M, KEY_COMMA, KEY_DOT, KEY_SLASH,
    };
    unsigned i;

    *shift = 0;
    switch (c) {
    case ' ': return KEY_SPACE;
    case '\n': return KEY_ENTER;
    case '\t': return KEY_TAB;
    case '\b': return KEY_BACKSPACE;
    case 0x1b: return KEY_ESC;
    }
    for (i = 0; i < sizeof keys; i++) {
        if (plain[i] == (char)c) return keys[i];
        if (shifted[i] == (char)c) { *shift = 1; return keys[i]; }
    }
    return 0;
}
#endif
