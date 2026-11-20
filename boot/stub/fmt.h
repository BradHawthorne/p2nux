/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
#ifndef P2NUX_FMT_H
#define P2NUX_FMT_H

#include <stdarg.h>
#include <stddef.h>

/*
 * The stub's formatter: the part of C's printf that the stub's log lines use. The conversions are %d, %u, %x, %s, %c
 * and %%, with the - and 0 flags, a field width, and the l length modifier (on the M33 a long is an int's width, so
 * no 64-bit arithmetic is linked). Like C's vsnprintf (C11 7.21.6.12), it writes at most size - 1 characters and a
 * terminating NUL, and returns the length the whole output would have had. Any other conversion is copied out as
 * written, so a slip shows in the log. The host test holds it to the host C library's snprintf, and checks that the
 * stub's sources use no other conversion.
 */
int fmt_v(char *buf, size_t size, const char *format, va_list ap);
int fmt(char *buf, size_t size, const char *format, ...) __attribute__((format(printf, 3, 4)));

#endif
