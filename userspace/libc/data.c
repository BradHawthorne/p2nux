// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* The process's globals: errno, the environment (the startup sets it, ../fdpic/start.c), and the startup's exit. */
#include <unistd.h>

int errno;
char **environ;

void p2_exit(int status);
void p2_exit(int status) { _exit(status); }

/* a failed assembly call (sys.S): -errno in, errno set, -1 out */
long p2_libc_error(long r);
long p2_libc_error(long r)
{
    errno = (int)-r;
    return -1;
}
