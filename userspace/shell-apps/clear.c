// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* clear — freestanding: ANSI erase + home (CDC tty). */
#include "tinyio.h"

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    p2_puts(P2_STDOUT, "\033[2J\033[H");
    return 0;
}