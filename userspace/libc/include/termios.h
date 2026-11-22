/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * The terminal: the kernel's struct termios (asm/termbits.h), which TCGETS and TCSETS take as it is, and the
 * POSIX calls over those ioctls.
 */
#ifndef P2_TERMIOS_H
#define P2_TERMIOS_H
#include <sys/types.h>
#include <asm/termbits.h>
#include <asm/ioctls.h>
int tcgetattr(int fd, struct termios *t);
int tcsetattr(int fd, int when, const struct termios *t);
void cfmakeraw(struct termios *t);
#endif
