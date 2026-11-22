/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * The libc's way into the kernel: Linux's Arm EABI calls, the number in r7, the arguments in r0-r5, through svc #0.
 * The kernel returns -errno for a failure, a value in [-4095, -1]; ret() puts it in errno and gives -1, as POSIX has
 * a call fail.
 */
#ifndef P2_LIBC_SYS_H
#define P2_LIBC_SYS_H
#include <errno.h>
#include <asm/unistd.h>

static inline long sys6(long n, long a, long b, long c, long d, long e, long f)
{
    register long r7 __asm__("r7") = n;
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    register long r3 __asm__("r3") = d;
    register long r4 __asm__("r4") = e;
    register long r5 __asm__("r5") = f;

    __asm__ __volatile__("svc #0" : "+r"(r0) : "r"(r7), "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5) : "memory");
    return r0;
}

#define sys3(n, a, b, c)    sys6((n), (long)(a), (long)(b), (long)(c), 0, 0, 0)
#define sys4(n, a, b, c, d) sys6((n), (long)(a), (long)(b), (long)(c), (long)(d), 0, 0)

static inline long ret(long r)
{
    if ((unsigned long)r > -4096UL) {
        errno = (int)-r;
        return -1;
    }
    return r;
}

/* a 64-bit argument in an even pair of registers, low word first (EABI, little-endian) */
#define LO(v) ((long)(unsigned long)(unsigned long long)(v))
#define HI(v) ((long)(unsigned long)((unsigned long long)(v) >> 32))
#endif
