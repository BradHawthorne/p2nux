/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/* Mounting (linux/mount.h's MS_ flags), and a block device's size in bytes (linux/fs.h's BLKGETSIZE64). */
#ifndef P2_SYS_MOUNT_H
#define P2_SYS_MOUNT_H
#include <stddef.h>
#include <asm/ioctl.h>
#include <linux/mount.h>
#define BLKGETSIZE64 _IOR(0x12, 114, size_t)
#define MNT_FORCE   1
#define MNT_DETACH  2
int mount(const char *source, const char *target, const char *type, unsigned long flags, const void *data);
int umount(const char *target);
int umount2(const char *target, int flags);
#endif
