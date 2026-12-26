// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* tinynet's system calls: Linux's Arm EABI numbers (arch/arm/tools/syscall.tbl) in r7, the arguments in r0-r5. */
#include "tinynet.h"

static long sys6(long n, long a, long b, long c, long d, long e, long f)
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

#define sys(n, a, b, c) sys6(n, (long)(a), (long)(b), (long)(c), 0, 0, 0)

long p2_open_mode(const char *path, int flags, unsigned mode) { return sys(5, path, flags, mode); }
long p2_rename(const char *from, const char *to) { return sys(38, from, to, 0); }
long p2_getpid(void) { return sys(20, 0, 0, 0); }
long p2_poll(struct p2_pollfd *fds, unsigned long n, int timeout_ms) { return sys(168, fds, n, timeout_ms); }
long p2_fstat(int fd, struct p2_stat *st) { return sys(197, fd, st, 0); }
long p2_socket(int family, int type, int protocol) { return sys(281, family, type, protocol); }
long p2_bind(int fd, const void *addr, int len) { return sys(282, fd, addr, len); }
long p2_connect(int fd, const void *addr, int len) { return sys(283, fd, addr, len); }
long p2_getrandom(void *buf, unsigned long n) { return sys(384, buf, n, 0); }   /* flags 0: wait only for the CRNG's init */
long p2_sendmsg(int fd, const struct p2_msghdr *m, int flags) { return sys(296, fd, m, flags); }
long p2_clock_gettime(int clock, struct p2_timespec *t) { return sys(403, clock, t, 0); }
long p2_clock_settime(int clock, const struct p2_timespec *t) { return sys(404, clock, t, 0); }

long p2_setsockopt(int fd, int level, int name, const void *value, int len)
{
    return sys6(294, fd, level, name, (long)value, len, 0);
}

long p2_sendto(int fd, const void *buf, size_t n, int flags, const void *to, int tolen)
{
    return sys6(290, fd, (long)buf, (long)n, flags, (long)to, tolen);
}

long p2_recv(int fd, void *buf, size_t n)
{
    return sys6(292, fd, (long)buf, (long)n, 0, 0, 0);
}

long p2_nanosleep(const struct p2_timespec *t)
{
    return sys6(407, P2_CLOCK_MONOTONIC, 0, (long)t, 0, 0, 0);     /* clock_nanosleep_time64, relative */
}

/* rt_sigaction's struct (include/linux/signal_types.h): the handler, the flags, the restorer, a 64-bit mask */
long p2_signal(int sig, void (*handler)(int))
{
    struct { void (*handler)(int); unsigned long flags; void (*restorer)(void); unsigned long mask[2]; } sa = {
        handler, 0, 0, { 0, 0 } };

    return sys6(174, sig, (long)&sa, 0, 8, 0, 0);
}
