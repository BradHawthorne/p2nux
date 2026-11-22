// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* tinynet's helpers, plain C over the system calls in tinynet_sys.c: clocks, the output line, small parsers. */
#include "tinynet.h"

uint64_t p2_now_us(void)
{
    struct p2_timespec t = { 0, 0 };

    p2_clock_gettime(P2_CLOCK_MONOTONIC, &t);
    return (uint64_t)t.sec * 1000000u + (uint64_t)t.nsec / 1000u;
}

uint64_t p2_now_ms(void)
{
    return p2_now_us() / 1000u;
}

void p2_sleep_ms(unsigned ms)
{
    struct p2_timespec t = { ms / 1000u, (long long)(ms % 1000u) * 1000000 };

    p2_nanosleep(&t);
}

void p2_l_mem(struct p2_line *l, const void *s, unsigned n)
{
    const char *p = s;

    while (n-- && l->n < sizeof(l->b))
        l->b[l->n++] = *p++;
}

void p2_l_s(struct p2_line *l, const char *s)
{
    while (*s && l->n < sizeof(l->b))
        l->b[l->n++] = *s++;
}

void p2_l_u(struct p2_line *l, uint64_t v)
{
    char t[20];
    unsigned i = 0;

    do {
        t[i++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    while (i && l->n < sizeof(l->b))
        l->b[l->n++] = t[--i];
}

void p2_l_i(struct p2_line *l, int64_t v)
{
    if (v < 0) {
        p2_l_s(l, "-");
        p2_l_u(l, (uint64_t)0 - (uint64_t)v);
    } else {
        p2_l_u(l, (uint64_t)v);
    }
}

void p2_l_ip(struct p2_line *l, uint32_t a)
{
    const uint8_t *b = (const uint8_t *)&a;
    int i;

    for (i = 0; i < 4; i++) {
        if (i)
            p2_l_s(l, ".");
        p2_l_u(l, b[i]);
    }
}

void p2_l_out(struct p2_line *l, int fd)
{
    p2_write_all(fd, l->b, l->n);
    l->n = 0;
}

int p2_atou(const char *s, unsigned *v)
{
    unsigned r = 0, k = 0;

    for (; *s; s++, k++) {
        if (*s < '0' || *s > '9' || k >= 9)
            return -1;
        r = r * 10 + (unsigned)(*s - '0');
    }
    if (!k)
        return -1;
    *v = r;
    return 0;
}

int p2_streq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

int p2_inet_aton(const char *s, uint32_t *a)
{
    uint8_t b[4];
    int i;

    for (i = 0; i < 4; i++) {
        unsigned v = 0, k = 0;

        for (; *s >= '0' && *s <= '9' && k < 3; s++, k++)
            v = v * 10 + (unsigned)(*s - '0');
        if (!k || v > 255 || (i < 3 ? *s != '.' : *s != 0))
            return -1;
        b[i] = (uint8_t)v;
        s++;
    }
    __builtin_memcpy(a, b, 4);
    return 0;
}

/*
 * libgcc's division by zero on Linux (__aeabi_idiv0 and __aeabi_ldiv0, lib1funcs.S) raises SIGFPE through raise(),
 * which a C library would supply: the signal sent to this process, as raise(3) does
 */
int raise(int sig);
int raise(int sig)
{
    return (int)p2_kill(p2_getpid(), sig);
}
