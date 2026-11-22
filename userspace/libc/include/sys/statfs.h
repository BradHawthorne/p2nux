/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * A file system's sizes. struct statfs is the kernel's struct statfs64 for Arm (asm-generic/statfs.h, packed to
 * 4-byte alignment: 84 bytes), which statfs64 fills.
 */
#ifndef P2_SYS_STATFS_H
#define P2_SYS_STATFS_H
#include <sys/types.h>
struct statfs {
    uint32_t f_type;
    uint32_t f_bsize;
    uint64_t f_blocks;
    uint64_t f_bfree;
    uint64_t f_bavail;
    uint64_t f_files;
    uint64_t f_ffree;
    struct { int val[2]; } f_fsid;
    uint32_t f_namelen;
    uint32_t f_frsize;
    uint32_t f_flags;
    uint32_t f_spare[4];
} __attribute__((packed, aligned(4)));
int statfs(const char *path, struct statfs *s);
int fstatfs(int fd, struct statfs *s);
#endif
