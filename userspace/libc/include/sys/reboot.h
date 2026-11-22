/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/* reboot(2)'s one-argument form: the commands of linux/reboot.h, the magic numbers added by the call. */
#ifndef P2_SYS_REBOOT_H
#define P2_SYS_REBOOT_H
#include <linux/reboot.h>
#define RB_AUTOBOOT    LINUX_REBOOT_CMD_RESTART
#define RB_HALT_SYSTEM LINUX_REBOOT_CMD_HALT
#define RB_POWER_OFF   LINUX_REBOOT_CMD_POWER_OFF
#define RB_ENABLE_CAD  LINUX_REBOOT_CMD_CAD_ON
#define RB_DISABLE_CAD LINUX_REBOOT_CMD_CAD_OFF
int reboot(int cmd);
#endif
