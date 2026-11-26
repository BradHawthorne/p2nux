/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * The console's US keymap: a Linux key code and the modifiers held become
 * the bytes a terminal sends. Pure C, host-tested.
 *
 * - Enter is CR, Backspace is DEL, Tab is HT and Shift+Tab is ESC [ Z.
 * - Ctrl with a letter, [ \ ] 2 6 - or Space gives its control code.
 * - Alt sends ESC before the key's bytes.
 * - Caps Lock inverts Shift for letters only.
 * - The arrows, Home, End, Insert, Delete, Page Up and Page Down, and F1-F12,
 *   send xterm's sequences (ESC [ A, ESC [ H, ESC [ 3 ~, ESC O P, ...).
 * - The keypad is always digits and operators (Num Lock on).
 */
#ifndef FJ_HSTX_KEYMAP_H
#define FJ_HSTX_KEYMAP_H

#include "fruitjam_hstx.h"	/* u8/u32 on the host and in the kernel */
#include <linux/input-event-codes.h>

#define FJ_KEYMAP_SHIFT		0x1u
#define FJ_KEYMAP_CTRL		0x2u
#define FJ_KEYMAP_ALT		0x4u
#define FJ_KEYMAP_CAPS		0x8u

#define FJ_KEYMAP_MAX		8u	/* the longest output: Alt, then a five-byte sequence */

/*
 * The bytes for one press (or repeat) of `code` with `mods` held, written to
 * out; returns how many (0 for a key that sends nothing, such as a modifier).
 */
unsigned int fj_keymap_bytes(unsigned int code, unsigned int mods, u8 out[FJ_KEYMAP_MAX]);

/* The modifier bit a key holds, or 0. Caps Lock is a toggle, not held, and is not one of these. */
unsigned int fj_keymap_modifier(unsigned int code);

#endif
