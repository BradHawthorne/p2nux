/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/* Opening files and fcntl; the flags are Linux's, with Arm's values (linux/fcntl.h, asm/fcntl.h). */
#ifndef P2_FCNTL_H
#define P2_FCNTL_H
#include <sys/types.h>
#include <linux/fcntl.h>
#define O_ASYNC FASYNC
int open(const char *path, int flags, ...);
int fcntl(int fd, int cmd, ...);
#endif
