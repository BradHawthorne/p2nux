// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* freestanding head */
#include "tinyio.h"

/* The count: -n N, -nN, or the obsolescent -N everyone types (head -3). The digits after it;
 * 0 when argv[*i] is no count, or -1 when the count is not digits. */
static int lines_arg(int argc, char **argv, int *i, unsigned *n) {
    const char *a = argv[*i], *s;
    unsigned v = 0;
    if (a[0] != '-' || !(a[1] == 'n' || (a[1] >= '0' && a[1] <= '9'))) return 0;
    s = a[1] != 'n' ? a + 1 : a[2] ? a + 2 : *i + 1 < argc ? argv[++*i] : "";
    if (!*s) return -1;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9' || v > 100000000u) return -1;
        v = v * 10u + (unsigned)(*s - '0');
    }
    *n = v;
    return 1;
}

int main(int argc, char **argv) {
    unsigned n = 10;
    const char *path = 0;
    for (int i = 1; i < argc; ++i) {
        int k = lines_arg(argc, argv, &i, &n);
        if (k > 0) continue;
        if (k || argv[i][0] == '-' || path) {
            p2_puts(P2_STDERR, "usage: head [-n lines] [file]\n");
            return 2;
        }
        path = argv[i];
    }
    int fd = P2_STDIN;
    if (path) {
        long o = p2_open(path, P2_O_RDONLY);
        if (o < 0) { p2_puts(P2_STDERR, "head: open failed\n"); return 1; }
        fd = (int)o;
    }
    char buf[1];
    unsigned lines = 0;
    while (lines < n) {
        long k = p2_read(fd, buf, 1);
        if (k <= 0) break;
        p2_write_all(P2_STDOUT, buf, 1);
        if (buf[0] == '\n') ++lines;
    }
    if (path) p2_close(fd);
    return 0;
}
