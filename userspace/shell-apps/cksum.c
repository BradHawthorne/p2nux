// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* cksum, freestanding: the IEEE CRC32 (zlib's, not POSIX cksum's) of a file or stdin, in hex, then its length and
 * its name. */
#include "tinyio.h"

static const uint32_t crc_tab[16] = {
    0x00000000u, 0x1db71064u, 0x3b6e20c8u, 0x26d930acu,
    0x76dc4190u, 0x6b6b51f4u, 0x4db26158u, 0x5005713cu,
    0xedb88320u, 0xf00f9344u, 0xd6d6a3e8u, 0xcb61b38cu,
    0x9b64c2b0u, 0x86d3d2d4u, 0xa00ae278u, 0xbdbdf21cu
};

static uint32_t crc32_update(uint32_t c, const uint8_t *p, unsigned long n) {
    while (n--) {
        c ^= *p++;
        c = crc_tab[c & 15] ^ (c >> 4);
        c = crc_tab[c & 15] ^ (c >> 4);
    }
    return c;
}

static int cksum_fd(int fd, uint32_t *out_crc, unsigned long *out_len) {
    uint8_t buf[256];
    uint32_t c = 0xffffffffu;
    unsigned long total = 0;
    for (;;) {
        long n = p2_read(fd, buf, sizeof buf);
        if (n < 0) return -1;
        if (n == 0) break;
        c = crc32_update(c, buf, (unsigned long)n);
        total += (unsigned long)n;
    }
    *out_crc = c ^ 0xffffffffu;
    *out_len = total;
    return 0;
}

static void print_result(uint32_t crc, unsigned long len, const char *name) {
    p2_put_hex(P2_STDOUT, crc, 8);
    p2_puts(P2_STDOUT, " ");
    p2_put_u(P2_STDOUT, len, 0);
    if (name) {
        p2_puts(P2_STDOUT, " ");
        p2_puts(P2_STDOUT, name);
    }
    p2_puts(P2_STDOUT, "\n");
}

int main(int argc, char **argv) {
    uint32_t crc = 0;
    unsigned long len = 0;
    if (argc <= 1) {
        if (cksum_fd(P2_STDIN, &crc, &len)) return 1;
        print_result(crc, len, "-");
        return 0;
    }
    int st = 0;
    for (int i = 1; i < argc; ++i) {
        long fd = p2_open(argv[i], P2_O_RDONLY);
        if (fd < 0) {
            p2_puts(P2_STDERR, "cksum: open failed\n");
            st = 1;
            continue;
        }
        if (cksum_fd((int)fd, &crc, &len)) {
            p2_close((int)fd);
            st = 1;
            continue;
        }
        p2_close((int)fd);
        print_result(crc, len, argv[i]);
    }
    return st;
}