// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * reboot: asks init for its shutdown, which stops the sessions, syncs, remounts every block device's mount read-only
 * and restarts. A user other than root may not signal init, and the root is a romfs, which keeps no set-uid bit: the
 * request goes to /dev/initctl, the FIFO init makes, which anyone may write and init itself reads (at sysvinit's
 * path; the request is one byte, 'r'). With no FIFO the open fails rather than waits, and root signals init itself.
 * The shell's builtin hands over to this program when its own request is refused.
 */
#include "tinyio.h"

int main(int argc, char **argv)
{
    long fd;

    (void)argv;
    if (argc != 1) {
        p2_puts(P2_STDERR, "usage: reboot\n");
        return 2;
    }
    fd = p2_open("/dev/initctl", P2_O_WRONLY | P2_O_NONBLOCK);
    if (fd >= 0) {
        long n = p2_write((int)fd, "r", 1);

        p2_close((int)fd);
        if (n == 1)
            return 0;
    }
    if (!p2_kill(1, 15))                                    /* SIGTERM: root, with no FIFO */
        return 0;
    p2_puts(P2_STDERR, "reboot: not permitted\n");
    return 1;
}
