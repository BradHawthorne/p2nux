// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * typekeys TEXT... - types TEXT on a virtual keyboard (Linux's uinput), as a person would at a keyboard: the console
 * and every other reader of keyboards see the keys. The arguments are joined by spaces; \n is Enter, \t Tab, \b
 * Backspace, \e Escape and \\ a backslash. For tests on a board with no one at it; needs CONFIG_INPUT_UINPUT.
 * Status 0 when every key was typed, 1 for a character no key types (nothing is typed), 2 for no uinput.
 */
#include <linux/input.h>
#include <linux/uinput.h>
#include "tinyio.h"
#include "typekeys_map.h"

static int ui;
/* static, so zeroed without the memset an initializer would call (there is no C library) */
static struct input_event e;
static struct uinput_setup setup;

static void event(unsigned type, unsigned code, int value)
{
    e.type = (unsigned short)type;
    e.code = (unsigned short)code;
    e.value = value;
    p2_write(ui, &e, sizeof e);
}

static void key(unsigned code, int shift)
{
    if (shift) { event(EV_KEY, KEY_LEFTSHIFT, 1); event(EV_SYN, SYN_REPORT, 0); }
    event(EV_KEY, code, 1); event(EV_SYN, SYN_REPORT, 0);
    event(EV_KEY, code, 0); event(EV_SYN, SYN_REPORT, 0);
    if (shift) { event(EV_KEY, KEY_LEFTSHIFT, 0); event(EV_SYN, SYN_REPORT, 0); }
}

/* The next character of the text from *s, its escape read; 0 at the end. */
static unsigned char next(const char **s)
{
    unsigned char c = (unsigned char)*(*s)++;

    if (c != '\\' || !**s) return c;
    c = (unsigned char)*(*s)++;
    return c == 'n' ? '\n' : c == 't' ? '\t' : c == 'b' ? '\b' : c == 'e' ? 0x1b : c;
}

int main(int argc, char **argv)
{
    static const char name[] = "typekeys";
    unsigned code, i;
    int a, shift;

    if (argc < 2) { p2_puts(P2_STDERR, "usage: typekeys TEXT...\n"); return 1; }
    for (a = 1; a < argc; a++) {        /* every character first: a text typed only in part would mislead */
        const char *s = argv[a];
        unsigned char c;
        while ((c = next(&s)))
            if (!typekeys_key(c, &shift)) {
                p2_puts(P2_STDERR, "typekeys: no key types character 0x"); p2_put_hex(P2_STDERR, c, 2);
                p2_puts(P2_STDERR, "\n");
                return 1;
            }
    }
    ui = (int)p2_open("/dev/uinput", P2_O_WRONLY);
    if (ui < 0) { p2_puts(P2_STDERR, "typekeys: /dev/uinput: no virtual keyboards here\n"); return 2; }
    setup.id.bustype = BUS_VIRTUAL;
    setup.id.vendor = 0x7032;
    setup.id.product = 0x0001;
    for (i = 0; i < sizeof name; i++) setup.name[i] = name[i];
    if (p2_ioctl(ui, UI_SET_EVBIT, (void *)EV_KEY) < 0) goto fail;
    for (code = 1; code < 128; code++)      /* the keys of a keyboard's main block: the console's handler wants KEY_A */
        if (p2_ioctl(ui, UI_SET_KEYBIT, (void *)(unsigned long)code) < 0) goto fail;
    if (p2_ioctl(ui, UI_DEV_SETUP, &setup) < 0 || p2_ioctl(ui, UI_DEV_CREATE, 0) < 0) goto fail;
    for (a = 1; a < argc; a++) {
        const char *s = argv[a];
        unsigned char c;
        if (a > 1) key(KEY_SPACE, 0);
        while ((c = next(&s))) {
            code = typekeys_key(c, &shift);
            key(code, shift);
        }
    }
    p2_ioctl(ui, UI_DEV_DESTROY, 0);
    p2_close(ui);
    return 0;
fail:
    p2_puts(P2_STDERR, "typekeys: /dev/uinput refused the keyboard\n");
    return 2;
}
