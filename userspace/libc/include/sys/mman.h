/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/* Mapping memory: mmap2, in 4096-byte units of offset (Arm). malloc's pages come from here. */
#ifndef P2_SYS_MMAN_H
#define P2_SYS_MMAN_H
#include <sys/types.h>
#include <linux/mman.h>
#define MAP_FAILED ((void *)-1)
void *mmap(void *addr, size_t n, int prot, int flags, int fd, off_t off);
int munmap(void *addr, size_t n);
#endif
