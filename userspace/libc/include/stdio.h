/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/* Only rename(2): the userland writes through write(2), with no buffered streams. */
#ifndef P2_STDIO_H
#define P2_STDIO_H
#include <stddef.h>
int rename(const char *from, const char *to);
#endif
