// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* The environment and number parsing. */
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

extern char **environ;

char *getenv(const char *name)
{
    size_t k = strlen(name);
    char **e;

    if (!k || strchr(name, '='))
        return 0;
    for (e = environ; e && *e; e++)
        if (!strncmp(*e, name, k) && (*e)[k] == '=')
            return *e + k + 1;
    return 0;
}

static int digit(int c, int base)
{
    int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'z' ? c - 'a' + 10 :
            c >= 'A' && c <= 'Z' ? c - 'A' + 10 : 99;

    return v < base ? v : -1;
}

/*
 * C's strtoull: leading space, a sign (a minus negates the result), base 0 (a 0x prefix is 16, a leading 0 is 8,
 * else 10) or 2-36. On overflow ULLONG_MAX and ERANGE; with no digits 0, and *end is s.
 */
unsigned long long strtoull(const char *restrict s, char **restrict end, int base)
{
    const char *p = s, *digits;
    unsigned long long v = 0;
    int neg = 0, over = 0, d;

    if (base < 0 || base == 1 || base > 36) {
        errno = EINVAL;
        if (end)
            *end = (char *)s;
        return 0;
    }
    while (*p == ' ' || (*p >= '\t' && *p <= '\r'))
        p++;
    if (*p == '+' || *p == '-')
        neg = *p++ == '-';
    if ((base == 0 || base == 16) && p[0] == '0' && (p[1] == 'x' || p[1] == 'X') && digit(p[2], 16) >= 0) {
        p += 2;
        base = 16;
    } else if (base == 0) {
        base = p[0] == '0' ? 8 : 10;
    }
    digits = p;
    for (; (d = digit((unsigned char)*p, base)) >= 0; p++) {
        if (v > (ULLONG_MAX - (unsigned)d) / (unsigned)base)
            over = 1;
        v = v * (unsigned)base + (unsigned)d;
    }
    if (end)
        *end = (char *)(p == digits ? s : p);
    if (over) {
        errno = ERANGE;
        return ULLONG_MAX;
    }
    return neg ? -v : v;
}

unsigned long strtoul(const char *restrict s, char **restrict end, int base)
{
    unsigned long long v = strtoull(s, end, base);
    const char *p = s;

    while (*p == ' ' || (*p >= '\t' && *p <= '\r'))
        p++;
    if (*p == '-' ? -v > ULONG_MAX : v > ULONG_MAX) {
        errno = ERANGE;
        return ULONG_MAX;
    }
    return (unsigned long)v;
}
