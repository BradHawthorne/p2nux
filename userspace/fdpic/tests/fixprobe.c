// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * The startup's board probe (not shipped): every kind of word the startup relocates, read after it ran. Pointers to
 * strings, to writable data and to functions sit in initialized data, so each is a .rofixup target; one names data one
 * past an array's end. It prints one line, `fixprobe: ok N` (N its argc) or `fixprobe: bad WHICH`, and exits 0 or 1:
 * run it again and again, since the read-only segment is shared between the execs (../README.md).
 */
#include "../../shell-apps/tinyio.h"

/* external and indexed by argc, so the compiler keeps each table and its words in initialized data */
int counter = 40;
int table[4] = { 1, 2, 3, 4 };
int add1(int v);
int twice(int v);
int add1(int v) { return v + 1; }
int twice(int v) { return v * 2; }
const char *words[] = { "alpha", "beta", "gamma" };
int (*ops[])(int) = { add1, twice };
int *where[] = { &counter, &table[0], &table[4] };   /* the last: one past the array */
const char *greeting = "fixprobe";

static int same(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

int main(int argc, char **argv);
int main(int argc, char **argv)
{
    const char *bad = 0;

    int k = argc > 1;                             /* 0 or 1: a run-time index the compiler cannot fold */

    if (!same(words[k * 2], k ? "gamma" : "alpha") || !same(words[1], "beta")) bad = "words";
    else if (ops[k](counter) != (k ? 80 : 41) || ops[1 - k](counter) != (k ? 41 : 80)) bad = "ops";
    else if (*where[0] != 40 || where[1 + k][k ? -1 : 3] != 4 || where[2] != table + 4) bad = "where";
    else if (!same(greeting, "fixprobe")) bad = "greeting";
    else if (!argv[0] || argv[argc]) bad = "argv";
    counter++;                                    /* each exec's data is its own: the next exec still reads 40 */
    p2_puts(P2_STDOUT, bad ? "fixprobe: bad " : "fixprobe: ok ");
    if (bad) p2_puts(P2_STDOUT, bad);
    else p2_put_u(P2_STDOUT, (unsigned long)argc, 0);
    p2_puts(P2_STDOUT, "\n");
    return bad != 0;
}
