/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/* The system call numbers (asm/unistd.h, Arm EABI), and SYS_ names for those the userland calls by number. */
#ifndef P2_SYS_SYSCALL_H
#define P2_SYS_SYSCALL_H
#include <asm/unistd.h>
#define SYS_mknod  __NR_mknod
#define SYS_reboot __NR_reboot
#define SYS_gettid __NR_gettid
#endif
