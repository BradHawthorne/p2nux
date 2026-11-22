// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* A directory's entries, a buffer of getdents64's records at a time. */
#include <dirent.h>
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>
#include "sys.h"

struct p2_dir {
    int fd;
    unsigned at, len;
    _Alignas(8) unsigned char buf[2048];
};

DIR *opendir(const char *path)
{
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR *d;

    if (fd < 0)
        return 0;
    d = malloc(sizeof *d);
    if (!d) {
        close(fd);
        return 0;
    }
    d->fd = fd;
    d->at = d->len = 0;
    return d;
}

struct dirent *readdir(DIR *d)
{
    struct dirent *e;

    if (d->at >= d->len) {
        long n = ret(sys3(__NR_getdents64, d->fd, d->buf, sizeof d->buf));

        if (n <= 0)                     /* the end (errno kept), or an error (errno set) */
            return 0;
        d->len = (unsigned)n;
        d->at = 0;
    }
    e = (struct dirent *)(d->buf + d->at);
    d->at += e->d_reclen;
    return e;
}

int closedir(DIR *d)
{
    int r = close(d->fd);

    free(d);
    return r;
}
