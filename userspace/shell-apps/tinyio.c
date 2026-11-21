// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
#include "tinyio.h"

/* The helpers, plain C over the system calls in tinyio_sys.c. */

void p2_write_all(int fd, const void *buf, unsigned long n) {
    const char *p = buf;
    while (n) {
        long k = p2_write(fd, p, n);
        if (k <= 0) return;
        p += (unsigned long)k;
        n -= (unsigned long)k;
    }
}

void p2_puts(int fd, const char *s) {
    const char *p = s;
    while (*p) ++p;
    p2_write_all(fd, s, (unsigned long)(p - s));
}

void p2_put_u(int fd, unsigned long v, unsigned width) {
    char tmp[20];
    unsigned i = 0;
    if (v == 0) tmp[i++] = '0';
    else {
        while (v) { tmp[i++] = (char)('0' + (v % 10)); v /= 10; }
    }
    while (width > i) { p2_write_all(fd, " ", 1); --width; }
    while (i) p2_write_all(fd, &tmp[--i], 1);
}

void p2_put_hex(int fd, unsigned long v, unsigned digits) {
    const char *H = "0123456789abcdef";
    char tmp[16];
    if (digits > 16) digits = 16;
    for (unsigned i = 0; i < digits; ++i)
        tmp[digits - 1 - i] = H[(v >> (4 * i)) & 0xf];
    p2_write_all(fd, tmp, digits);
}
