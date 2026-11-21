// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * uname [-snrvma]: the machine's names from uname(2), as POSIX's uname prints them - -s the system (the default),
 * -n the node, -r the release, -v the version, -m the machine, -a all five - in that order, a space between.
 */
#include "tinyio.h"

int main(int argc, char **argv) {
    static const char flags[] = "snrvm";
    struct p2_utsname u;
    unsigned want = 0, first = 1;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] != '-' || !a[1]) {
            p2_puts(P2_STDERR, "usage: uname [-snrvma]\n");
            return 2;
        }
        for (const char *c = a + 1; *c; c++) {
            unsigned bit = 0;
            for (unsigned k = 0; k < 5; k++)
                if (*c == flags[k])
                    bit = 1u << k;
            if (*c == 'a')
                bit = 31u;
            if (!bit) {
                p2_puts(P2_STDERR, "usage: uname [-snrvma]\n");
                return 2;
            }
            want |= bit;
        }
    }
    if (!want)
        want = 1u;
    if (p2_uname(&u) < 0) {
        p2_puts(P2_STDERR, "uname: failed\n");
        return 1;
    }
    for (unsigned k = 0; k < 5; k++) {
        if (!(want & 1u << k))
            continue;
        if (!first)
            p2_puts(P2_STDOUT, " ");
        p2_puts(P2_STDOUT, u.field[k]);
        first = 0;
    }
    p2_puts(P2_STDOUT, "\n");
    return 0;
}
