/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/* ioctl, with the terminal's and the sockets' requests (asm/ioctls.h, linux/sockios.h). */
#ifndef P2_SYS_IOCTL_H
#define P2_SYS_IOCTL_H
#include <asm/ioctls.h>
#include <linux/sockios.h>
int ioctl(int fd, unsigned long request, ...);
#endif
