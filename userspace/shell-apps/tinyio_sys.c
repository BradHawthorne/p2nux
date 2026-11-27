// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* tinyio's system calls: Linux's Arm EABI numbers in r7, the arguments in r0-r3, through svc #0. */
#include "tinyio.h"

static long syscall3(long n, long a, long b, long c) {
    register long r7 __asm__("r7") = n;
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    __asm__ __volatile__("svc #0" : "+r"(r0) : "r"(r7), "r"(r1), "r"(r2) : "memory");
    return r0;
}
/* reboot(2)'s four arguments; only reboot calls it */
static long syscall4(long n, long a, long b, long c, long d) {
    register long r7 __asm__("r7") = n;
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    register long r3 __asm__("r3") = d;
    __asm__ __volatile__("svc #0" : "+r"(r0) : "r"(r7), "r"(r1), "r"(r2), "r"(r3) : "memory");
    return r0;
}

long p2_write(int fd, const void *buf, unsigned long n) {
    return syscall3(4, fd, (long)buf, (long)n);
}
long p2_read(int fd, void *buf, unsigned long n) {
    return syscall3(3, fd, (long)buf, (long)n);
}
long p2_open(const char *path, int flags) {
    return syscall3(5, (long)path, flags, 0);
}
long p2_close(int fd) {
    return syscall3(6, fd, 0, 0);
}
long p2_lseek(int fd, long offset, int whence) {
    return syscall3(19, fd, offset, whence);
}
void p2_exit(int code) {
    syscall3(1, code, 0, 0);
    for (;;) {}
}
long p2_sync(void) {
    return syscall3(36, 0, 0, 0);
}
long p2_uname(struct p2_utsname *u) {
    return syscall3(122, (long)u, 0, 0);
}
long p2_kill(long pid, int sig) {
    return syscall3(37, pid, sig, 0);
}
long p2_reboot(unsigned long magic, unsigned long magic2, unsigned long cmd, unsigned long arg) {
    return syscall4(88, (long)magic, (long)magic2, (long)cmd, (long)arg);
}

long p2_ioctl(int fd, unsigned long req, void *arg) {
    return syscall3(54, fd, (long)req, (long)arg);
}
