/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * Clocks and sleeping, on the time64 calls: struct timespec is the kernel's __kernel_timespec (linux/time_types.h)
 * on a little-endian 32-bit machine, a 64-bit tv_sec and tv_nsec in the low half of the next 64 bits. The high half
 * is unnamed: a 32-bit kernel drops it (get_timespec64, kernel/time/time.c) and writes it 0.
 */
#ifndef P2_TIME_H
#define P2_TIME_H
#include <sys/types.h>
struct timespec {
    time_t tv_sec;
    long tv_nsec;
    long : 32;
};
#define CLOCK_REALTIME  0
#define CLOCK_MONOTONIC 1
#define TIMER_ABSTIME   1
int clock_gettime(clockid_t clock, struct timespec *t);
int clock_settime(clockid_t clock, const struct timespec *t);
int clock_nanosleep(clockid_t clock, int flags, const struct timespec *t, struct timespec *rest);
int nanosleep(const struct timespec *t, struct timespec *rest);
time_t time(time_t *t);
#endif
