/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/* Freestanding I/O for the board's small programs: Linux's system calls, no C library. */
#ifndef P2_TINYIO_H
#define P2_TINYIO_H
#include <stddef.h>
#include <stdint.h>

enum {
    P2_O_RDONLY = 0,
    P2_O_WRONLY = 1,
    P2_O_RDWR = 2,
    P2_O_NONBLOCK = 04000,  /* Linux's on Arm: a FIFO's open fails, not waits, with no reader (reboot) */
    P2_STDIN = 0,
    P2_STDOUT = 1,
    P2_STDERR = 2,
    P2_SEEK_SET = 0,
    P2_SEEK_END = 2
};

long p2_write(int fd, const void *buf, unsigned long n);
long p2_read(int fd, void *buf, unsigned long n);
long p2_open(const char *path, int flags);
long p2_close(int fd);
/* The new offset, or a negative errno: -ESPIPE for a pipe or a terminal (tail then reads it as a stream). */
long p2_lseek(int fd, long offset, int whence);
void p2_exit(int code) __attribute__((noreturn));
long p2_sync(void);
long p2_reboot(unsigned long magic, unsigned long magic2, unsigned long cmd, unsigned long arg);
long p2_kill(long pid, int sig);
long p2_ioctl(int fd, unsigned long req, void *arg);
/* the kernel's new_utsname: the system, node, release, version and machine, then the domain; 65 bytes each */
struct p2_utsname { char field[6][65]; };
long p2_uname(struct p2_utsname *u);

void p2_write_all(int fd, const void *buf, unsigned long n);
void p2_puts(int fd, const char *s);
void p2_put_u(int fd, unsigned long v, unsigned width);
void p2_put_hex(int fd, unsigned long v, unsigned digits);
#endif
