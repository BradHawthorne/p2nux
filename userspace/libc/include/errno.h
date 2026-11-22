/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/* errno, one for the process (single-threaded); the values are Linux's (asm/errno.h). */
#ifndef P2_ERRNO_H
#define P2_ERRNO_H
#include <asm/errno.h>
extern int errno;
#endif
