// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* freestanding hexdump -C */
#include "tinyio.h"

int main(int argc, char **argv) {
    const char *path = 0;
    if (argc > 2) { p2_puts(P2_STDERR, "usage: hexdump [file]\n"); return 2; }
    if (argc == 2) {
        if (argv[1][0] == '-') { p2_puts(P2_STDERR, "usage: hexdump [file]\n"); return 2; }
        path = argv[1];
    }
    int fd = P2_STDIN;
    if (path) {
        long o = p2_open(path, P2_O_RDONLY);
        if (o < 0) { p2_puts(P2_STDERR, "hexdump: open failed\n"); return 1; }
        fd = (int)o;
    }
    unsigned char buf[16];
    unsigned long off = 0;
    for (;;) {
        unsigned got = 0;
        while (got < 16) {
            long k = p2_read(fd, buf + got, 16 - got);
            if (k <= 0) break;
            got += (unsigned)k;
        }
        if (!got) break;
        p2_put_hex(P2_STDOUT, off, 8);
        p2_write_all(P2_STDOUT, "  ", 2);
        for (unsigned i = 0; i < 16; ++i) {
            if (i < got) {
                p2_put_hex(P2_STDOUT, buf[i], 2);
                p2_write_all(P2_STDOUT, " ", 1);
            } else p2_write_all(P2_STDOUT, "   ", 3);
            if (i == 7) p2_write_all(P2_STDOUT, " ", 1);
        }
        p2_write_all(P2_STDOUT, " |", 2);
        for (unsigned i = 0; i < got; ++i) {
            unsigned char c = buf[i];
            char ch = (c >= 32 && c < 127) ? (char)c : '.';
            p2_write_all(P2_STDOUT, &ch, 1);
        }
        p2_write_all(P2_STDOUT, "|\n", 2);
        off += got;
        if (got < 16) break;
    }
    if (path) p2_close(fd);
    return 0;
}
