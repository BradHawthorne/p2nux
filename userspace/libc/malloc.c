// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * Memory, as the board has it: no MMU and no brk, so each allocation is its own anonymous mapping (the kernel's
 * nommu mmap takes whole pages), its size kept in the 8 bytes before the pointer, which stays 8-byte aligned.
 * free unmaps it. The same scheme as the C library this replaces (uClibc-ng's malloc-simple, as configured for
 * this toolchain), so the userland's memory use is unchanged. realloc keeps a block that already holds n bytes.
 */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#define HEAD 8
/* MAP_UNINITIALIZED: the kernel may skip clearing the pages (only with CONFIG_MMAP_ALLOW_UNINITIALIZED) */
#define MAP_FLAGS (MAP_SHARED | MAP_ANONYMOUS | MAP_UNINITIALIZED)

void *malloc(size_t n)
{
    unsigned char *p;

    if (n == 0)
        n = 1;
    if (n > (size_t)-1 - HEAD) {
        errno = ENOMEM;
        return 0;
    }
    p = mmap(0, n + HEAD, PROT_READ | PROT_WRITE, MAP_FLAGS, -1, 0);
    if (p == MAP_FAILED) {
        errno = ENOMEM;
        return 0;
    }
    *(size_t *)p = n;
    return p + HEAD;
}

void free(void *p)
{
    unsigned char *b;

    if (!p)
        return;
    b = (unsigned char *)p - HEAD;
    munmap(b, *(size_t *)b + HEAD);
}

void *calloc(size_t count, size_t size)
{
    size_t n = count * size;
    void *p;

    if (size && n / size != count) {
        errno = ENOMEM;
        return 0;
    }
    p = malloc(n);
    if (p)
        memset(p, 0, n);
    return p;
}

void *realloc(void *p, size_t n)
{
    size_t had;
    void *q;

    if (!p)
        return malloc(n);
    if (!n) {
        free(p);
        return 0;
    }
    had = *(size_t *)((unsigned char *)p - HEAD);
    if (n <= had)
        return p;
    q = malloc(n);
    if (!q)
        return 0;
    memcpy(q, p, had);
    free(p);
    return q;
}
