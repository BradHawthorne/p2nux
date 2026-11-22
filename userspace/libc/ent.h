/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * One line of /etc/passwd or /etc/group split in place: the fields between colons, null-terminated where the colons
 * were. Pure: no I/O, so tests/test_libc.py runs it on the host.
 */
#ifndef P2_LIBC_ENT_H
#define P2_LIBC_ENT_H
#include <stddef.h>

/* the line's first `want` fields into f (the line's end ends the last); 0, or -1 with fewer fields */
static inline int ent_split(char *line, char **f, int want)
{
    int n = 0;

    f[n++] = line;
    for (; *line && *line != '\n'; line++) {
        if (*line == ':') {
            *line = 0;
            if (n == want)
                return -1;
            f[n++] = line + 1;
        }
    }
    *line = 0;
    return n == want ? 0 : -1;
}

/* a decimal id: 0 and *v, or -1 for an empty field, a non-digit or more than 32 bits */
static inline int ent_id(const char *s, unsigned *v)
{
    unsigned long long x = 0;

    if (!*s)
        return -1;
    for (; *s; s++) {
        if (*s < '0' || *s > '9')
            return -1;
        x = x * 10 + (unsigned)(*s - '0');
        if (x > 0xffffffffu)
            return -1;
    }
    *v = (unsigned)x;
    return 0;
}

#endif
