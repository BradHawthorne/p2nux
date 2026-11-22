// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* The C half of the board's program startup (start.S): the fixups, before r9 holds the GOT; then main. */
#include "fixup.h"

uint32_t p2_start_fixup(const struct p2_loadmap *m, const uint32_t *list, const uint32_t *end);

uint32_t p2_start_fixup(const struct p2_loadmap *m, const uint32_t *list, const uint32_t *end)
{
    return p2_fixup(m, list, end);
}

/*
 * A program on the board's libc (../libc) has environ, which it reads for its environment, as a C library's startup
 * sets it; one without it (the shell apps) leaves the weak reference null. p2_exit is the program's own exit call.
 */
extern char **environ __attribute__((weak));
int main(int argc, char **argv, char **envp);
void p2_exit(int status);
void p2_start_main(int argc, char **argv, char **envp);

void p2_start_main(int argc, char **argv, char **envp)
{
    if (&environ)
        environ = envp;
    p2_exit(main(argc, argv, envp));
}
