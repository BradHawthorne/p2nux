/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/* Memory and load: the kernel's struct sysinfo (linux/sysinfo.h). */
#ifndef P2_SYS_SYSINFO_H
#define P2_SYS_SYSINFO_H
#include <linux/sysinfo.h>
int sysinfo(struct sysinfo *info);
#endif
