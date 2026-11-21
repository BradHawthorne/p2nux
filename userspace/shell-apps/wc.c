// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* freestanding wc [-lwc] [file]: lines, words and bytes, or those asked, seven columns each; one count
 * alone is printed bare, as wc prints it */
#include "tinyio.h"

int main(int argc, char **argv) {
    const char *path = 0;
    unsigned show = 0;
    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if (a[0] == '-') {
            do {
                if (*++a == 'l') show |= 1;
                else if (*a == 'w') show |= 2;
                else if (*a == 'c') show |= 4;
                else { p2_puts(P2_STDERR, "usage: wc [-lwc] [file]\n"); return 2; }
            } while (a[1]);
        } else if (path) {
            p2_puts(P2_STDERR, "usage: wc [-lwc] [file]\n");
            return 2;
        } else {
            path = a;
        }
    }
    int fd = P2_STDIN;
    if (path) {
        long o = p2_open(path, P2_O_RDONLY);
        if (o < 0) { p2_puts(P2_STDERR, "wc: open failed\n"); return 1; }
        fd = (int)o;
    }
    unsigned long count[3] = {0, 0, 0};             /* lines, words, bytes */
    int in_word = 0;
    char buf[256];
    for (;;) {
        long k = p2_read(fd, buf, sizeof buf);
        if (k <= 0) break;
        for (long i = 0; i < k; ++i) {
            unsigned char c = (unsigned char)buf[i];
            ++count[2];
            if (c == '\n') ++count[0];
            int sp = (c == ' ' || c == '\t' || c == '\n' || c == '\r');
            if (sp) in_word = 0;
            else if (!in_word) { in_word = 1; ++count[1]; }
        }
    }
    if (path) p2_close(fd);
    if (!show) show = 7;
    const char *sep = "";
    for (unsigned j = 0; j < 3; ++j) {
        if (!(show & (1u << j))) continue;
        p2_puts(P2_STDOUT, sep);
        p2_put_u(P2_STDOUT, count[j], show & (show - 1) ? 7 : 0);
        sep = " ";
    }
    if (path) {
        p2_write_all(P2_STDOUT, " ", 1);
        p2_puts(P2_STDOUT, path);
    }
    p2_write_all(P2_STDOUT, "\n", 1);
    return 0;
}
