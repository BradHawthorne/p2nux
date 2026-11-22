/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/* The kernel's names: struct new_utsname (linux/utsname.h), which uname(2) fills on Arm. */
#ifndef P2_SYS_UTSNAME_H
#define P2_SYS_UTSNAME_H
struct utsname {
    char sysname[65];
    char nodename[65];
    char release[65];
    char version[65];
    char machine[65];
    char domainname[65];
};
int uname(struct utsname *u);
#endif
