// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * tail, freestanding: the last lines of a file or of standard input.
 *
 *   tail [-n [+]lines] [file]     10 lines by default; -n 0 prints nothing; -N is -n N;
 *                                 -n +N prints from line N on, read straight through
 *
 * A file that seeks is read from its end in 512-byte blocks until the lines are found, then copied from
 * there, so its size costs nothing. Standard input or a pipe keeps its last RING bytes as they pass and
 * prints the lines from those at the end; lines further back than that are gone, and all RING bytes are
 * printed. A final newline ends the last line rather than starting an empty one.
 */
#include "tinyio.h"

#define RING 16384u

static char ring[RING];
static char block[512];

static int streq(const char *a, const char *b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

/* The count: -n N, -nN, or the obsolescent -N everyone types (tail -2). The digits after it, with +
 * (from line N) in *plus; 0 when argv[*i] is no count, or -1 when the count is not digits. */
static int lines_arg(int argc, char **argv, int *i, unsigned *n, int *plus) {
    const char *a = argv[*i], *s;
    unsigned v = 0;
    if (a[0] != '-' || !(a[1] == 'n' || (a[1] >= '0' && a[1] <= '9'))) return 0;
    s = a[1] != 'n' ? a + 1 : a[2] ? a + 2 : *i + 1 < argc ? argv[++*i] : "";
    if ((*plus = *s == '+')) ++s;
    if (!*s) return -1;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9' || v > 100000000u) return -1;
        v = v * 10u + (unsigned)(*s - '0');
    }
    *n = v;
    return 1;
}

static int usage(void) {
    p2_puts(P2_STDERR, "usage: tail [-n lines] [file]\n");
    return 2;
}

/* The offset of the first byte of the last n lines of a seekable fd of `size` bytes; -1 if a read fails. */
static long start_of_last(int fd, long size, unsigned n) {
    unsigned found = 0;
    long pos = size;
    while (pos > 0) {
        long len = pos > (long)sizeof(block) ? (long)sizeof(block) : pos;
        long got = 0;
        pos -= len;
        if (p2_lseek(fd, pos, P2_SEEK_SET) != pos) return -1;
        while (got < len) {
            long k = p2_read(fd, block + got, (unsigned long)(len - got));
            if (k <= 0) return -1;
            got += k;
        }
        for (long i = len - 1; i >= 0; --i)
            if (block[i] == '\n' && pos + i != size - 1 && ++found == n)
                return pos + i + 1;
    }
    return 0;
}

static int tail_seekable(int fd, long size, unsigned n) {
    long start = start_of_last(fd, size, n);
    if (start < 0 || p2_lseek(fd, start, P2_SEEK_SET) != start) return -1;
    for (;;) {
        long k = p2_read(fd, block, sizeof(block));
        if (k < 0) return -1;
        if (k == 0) return 0;
        p2_write_all(P2_STDOUT, block, (unsigned long)k);
    }
}

static int tail_from(int fd, unsigned n) {
    long k, i;
    while ((k = p2_read(fd, block, sizeof(block))) > 0) {
        for (i = 0; n > 1 && i < k; ) if (block[i++] == '\n') --n;
        if (n <= 1) p2_write_all(P2_STDOUT, block + i, (unsigned long)(k - i));
    }
    return k < 0 ? -1 : 0;
}

static int tail_stream(int fd, unsigned n) {
    unsigned long total = 0;
    unsigned head = 0;                  /* where the next byte goes */
    for (;;) {
        unsigned room = RING - head;
        long k = p2_read(fd, ring + head, room);
        if (k < 0) return -1;
        if (k == 0) break;
        total += (unsigned long)k;
        head = (head + (unsigned)k) % RING;
    }
    unsigned have = total < RING ? (unsigned)total : RING;
    unsigned first = (head + RING - have) % RING;       /* the oldest byte kept */
    unsigned found = 0, from = have;                     /* from: the first kept byte to print, 0..have */
    for (unsigned i = have; i-- > 0;) {
        char c = ring[(first + i) % RING];
        if (c == '\n' && i != have - 1 && ++found == n) { from = i + 1; break; }
    }
    if (found < n) from = 0;
    unsigned at = (first + from) % RING, left = have - from;
    if (at + left > RING) {
        p2_write_all(P2_STDOUT, ring + at, RING - at);
        left -= RING - at;
        at = 0;
    }
    p2_write_all(P2_STDOUT, ring + at, left);
    return 0;
}

int main(int argc, char **argv) {
    unsigned n = 10;
    const char *path = 0;
    int from = 0;
    for (int i = 1; i < argc; ++i) {
        int k = lines_arg(argc, argv, &i, &n, &from);
        if (k > 0) continue;
        if (k || (argv[i][0] == '-' && argv[i][1]) || path) return usage();
        path = argv[i];
    }
    int fd = P2_STDIN;
    if (path && !streq(path, "-")) {
        long o = p2_open(path, P2_O_RDONLY);
        if (o < 0) { p2_puts(P2_STDERR, "tail: open failed\n"); return 1; }
        fd = (int)o;
    }
    int r = 0;
    if (from) {
        r = tail_from(fd, n);
    } else if (n) {
        /* A pipe does not seek; a /proc file seeks but says its end is 0: both are read as streams (an
         * empty file too, which the stream prints as nothing). The stream starts where the seek left it. */
        long size = p2_lseek(fd, 0, P2_SEEK_END);
        if (size == 0 && p2_lseek(fd, 0, P2_SEEK_SET) != 0) size = -1;
        r = size > 0 ? tail_seekable(fd, size, n) : tail_stream(fd, n);
    }
    if (fd != P2_STDIN) p2_close(fd);
    if (r) { p2_puts(P2_STDERR, "tail: read failed\n"); return 1; }
    return 0;
}
