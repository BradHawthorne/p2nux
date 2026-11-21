// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * grep, freestanding: fixed strings
 *
 *   grep [-i] [-n] [-v] [-c] [-l] [-H] PATTERN [FILE...]
 *
 * PATTERN is a fixed string (no regular expressions yet), matched anywhere in
 * a line. -i ignores ASCII case, -n prefixes the line number, -v selects the lines that do not match,
 * -c prints the count instead of the lines, -l prints only the names of the files with a match, -H
 * prefixes the file name (the default with more than one file). With no FILE or "-", standard input.
 * Exit status: 0 when something matched, 1 when nothing did, 2 on a usage or open error - as grep.
 * Lines longer than the buffer are matched in pieces of the buffer's size.
 */
#include "tinyio.h"

#define LINE_MAX 4096u

static int flag_i, flag_n, flag_v, flag_c, flag_l, flag_h;
static const char *pattern;
static unsigned plen;

static char lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static int line_matches(const char *s, unsigned n)
{
    unsigned i, j;

    if (!plen)
        return 1;
    for (i = 0; i + plen <= n; i++) {
        for (j = 0; j < plen; j++) {
            char a = s[i + j], b = pattern[j];

            if (flag_i) {
                a = lower(a);
                b = lower(b);
            }
            if (a != b)
                break;
        }
        if (j == plen)
            return 1;
    }
    return 0;
}

/* One file; returns 1 when a line was selected, 0 when none, -1 when it could not be opened. */
static int grep_fd(int fd, const char *name, int show_name)
{
    static char buf[LINE_MAX];
    unsigned n = 0, lineno = 0;
    unsigned long count = 0;
    int selected = 0, eof = 0;

    while (!eof) {
        char c;
        long k = p2_read(fd, &c, 1);

        if (k <= 0) {
            eof = 1;
            if (!n)
                break;
            c = '\n';
        }
        if (c != '\n' && n < LINE_MAX - 1) {
            buf[n++] = c;
            continue;
        }
        if (c != '\n') {                        /* the buffer is full: match this piece, keep reading the line */
            buf[n] = 0;
            if (line_matches(buf, n) != flag_v)
                selected = 1;
            n = 0;
            continue;
        }
        buf[n] = 0;
        lineno++;
        if (line_matches(buf, n) != flag_v) {
            selected = 1;
            count++;
            if (flag_l)
                break;
            if (!flag_c) {
                if (show_name) {
                    p2_puts(P2_STDOUT, name);
                    p2_puts(P2_STDOUT, ":");
                }
                if (flag_n) {
                    p2_put_u(P2_STDOUT, lineno, 0);
                    p2_puts(P2_STDOUT, ":");
                }
                p2_write_all(P2_STDOUT, buf, n);
                p2_puts(P2_STDOUT, "\n");
            }
        }
        n = 0;
    }
    if (flag_l) {
        if (selected) {
            p2_puts(P2_STDOUT, name);
            p2_puts(P2_STDOUT, "\n");
        }
    } else if (flag_c) {
        if (show_name) {
            p2_puts(P2_STDOUT, name);
            p2_puts(P2_STDOUT, ":");
        }
        p2_put_u(P2_STDOUT, count, 0);
        p2_puts(P2_STDOUT, "\n");
    }
    return selected;
}

static int usage(void)
{
    p2_puts(P2_STDERR, "usage: grep [-i] [-n] [-v] [-c] [-l] [-H] PATTERN [FILE...]\n");
    return 2;
}

int main(int argc, char **argv)
{
    int i = 1, files, any = 0, error = 0;

    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        const char *o = argv[i] + 1;

        if (o[0] == '-' && !o[1]) {             /* "--": the pattern follows */
            i++;
            break;
        }
        for (; *o; o++) {
            switch (*o) {
            case 'i': flag_i = 1; break;
            case 'n': flag_n = 1; break;
            case 'v': flag_v = 1; break;
            case 'c': flag_c = 1; break;
            case 'l': flag_l = 1; break;
            case 'H': flag_h = 1; break;
            default: return usage();
            }
        }
        i++;
    }
    if (i >= argc)
        return usage();
    pattern = argv[i++];
    for (plen = 0; pattern[plen]; plen++)
        ;
    files = argc - i;
    if (files == 0) {
        any = grep_fd(P2_STDIN, "(standard input)", flag_h) > 0;
    } else {
        int show_name = flag_h || files > 1;

        for (; i < argc; i++) {
            int r;

            if (argv[i][0] == '-' && !argv[i][1]) {
                r = grep_fd(P2_STDIN, "(standard input)", show_name);
            } else {
                long fd = p2_open(argv[i], P2_O_RDONLY);

                if (fd < 0) {
                    p2_puts(P2_STDERR, "grep: ");
                    p2_puts(P2_STDERR, argv[i]);
                    p2_puts(P2_STDERR, ": cannot open\n");
                    error = 1;
                    continue;
                }
                r = grep_fd((int)fd, argv[i], show_name);
                p2_close((int)fd);
            }
            if (r > 0)
                any = 1;
        }
    }
    if (error && !any)
        return 2;
    return any ? 0 : 1;
}
