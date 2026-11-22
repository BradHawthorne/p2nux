/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/* The types the system calls take, at Linux's 32-bit Arm widths: files and times are 64-bit. */
#ifndef P2_SYS_TYPES_H
#define P2_SYS_TYPES_H
#include <stddef.h>
#include <stdint.h>
typedef int ssize_t;
typedef long long off_t;
typedef long long off64_t;
typedef int pid_t;
typedef unsigned uid_t;
typedef unsigned gid_t;
typedef unsigned mode_t;
typedef unsigned nlink_t;
typedef unsigned long long dev_t;
typedef unsigned long long ino_t;
typedef long long time_t;
typedef long blksize_t;
typedef long long blkcnt_t;
typedef int clockid_t;
#endif
