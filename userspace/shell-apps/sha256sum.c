// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * sha256sum [FILE...]: each file's SHA-256 (FIPS 180-4), or standard input's, in coreutils' form: the digest in
 * hex, two spaces, the name ("-" for standard input).
 */
#include "tinyio.h"

enum { BLK = 64 };

struct sha256 {
    uint32_t h[8];
    uint8_t buf[BLK];
    unsigned fill;
    uint64_t bits;
};

static uint32_t rotr(uint32_t x, unsigned n) { return (x >> n) | (x << (32u - n)); }

static void sha256_init(struct sha256 *s)
{
    static const uint32_t iv[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };
    unsigned i;
    for (i = 0; i < 8; ++i)
        s->h[i] = iv[i];
    s->fill = 0;
    s->bits = 0;
}

static void sha256_block(struct sha256 *s, const uint8_t b[BLK])
{
    static const uint32_t K[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    };
    uint32_t w[64], a, b0, c, d, e, f, g, h, t1, t2;
    unsigned i;

    for (i = 0; i < 16; ++i)
        w[i] = ((uint32_t)b[i * 4] << 24) | ((uint32_t)b[i * 4 + 1] << 16) |
               ((uint32_t)b[i * 4 + 2] << 8) | (uint32_t)b[i * 4 + 3];
    for (; i < 64; ++i) {
        uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    a = s->h[0]; b0 = s->h[1]; c = s->h[2]; d = s->h[3];
    e = s->h[4]; f = s->h[5]; g = s->h[6]; h = s->h[7];
    for (i = 0; i < 64; ++i) {
        uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        uint32_t maj = (a & b0) ^ (a & c) ^ (b0 & c);
        t1 = h + S1 + ch + K[i] + w[i];
        t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b0; b0 = a; a = t1 + t2;
    }
    s->h[0] += a; s->h[1] += b0; s->h[2] += c; s->h[3] += d;
    s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}

static void sha256_update(struct sha256 *s, const uint8_t *p, unsigned long n)
{
    s->bits += (uint64_t)n * 8u;
    while (n) {
        unsigned room = BLK - s->fill, take = (unsigned)n;
        if (take > room)
            take = room;
        {
            unsigned i;
            for (i = 0; i < take; ++i)
                s->buf[s->fill + i] = p[i];
        }
        s->fill += take;
        p += take;
        n -= take;
        if (s->fill == BLK) {
            sha256_block(s, s->buf);
            s->fill = 0;
        }
    }
}

static void sha256_final(struct sha256 *s, uint8_t out[32])
{
    unsigned i;
    uint64_t bits = s->bits;

    s->buf[s->fill++] = 0x80;
    if (s->fill > 56) {
        while (s->fill < BLK)
            s->buf[s->fill++] = 0;
        sha256_block(s, s->buf);
        s->fill = 0;
    }
    while (s->fill < 56)
        s->buf[s->fill++] = 0;
    for (i = 0; i < 8; ++i)
        s->buf[56 + i] = (uint8_t)(bits >> (56u - 8u * i));
    sha256_block(s, s->buf);
    for (i = 0; i < 8; ++i) {
        out[i * 4] = (uint8_t)(s->h[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(s->h[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(s->h[i] >> 8);
        out[i * 4 + 3] = (uint8_t)s->h[i];
    }
}

static int hash_fd(int fd, uint8_t out[32])
{
    struct sha256 s;
    uint8_t buf[256];

    sha256_init(&s);
    for (;;) {
        long n = p2_read(fd, buf, sizeof buf);

        if (n < 0)
            return -1;
        if (n == 0)
            break;
        sha256_update(&s, buf, (unsigned long)n);
    }
    sha256_final(&s, out);
    return 0;
}

static void print_digest(const uint8_t d[32], const char *name)
{
    unsigned i;
    for (i = 0; i < 32; ++i)
        p2_put_hex(P2_STDOUT, d[i], 2);
    p2_puts(P2_STDOUT, "  ");
    p2_puts(P2_STDOUT, name ? name : "-");
    p2_puts(P2_STDOUT, "\n");
}

int main(int argc, char **argv)
{
    uint8_t dig[32];
    int st = 0, i;

    if (argc <= 1) {
        if (hash_fd(P2_STDIN, dig))
            return 1;
        print_digest(dig, "-");
        return 0;
    }
    for (i = 1; i < argc; ++i) {
        long fd = p2_open(argv[i], P2_O_RDONLY);
        if (fd < 0) {
            p2_puts(P2_STDERR, "sha256sum: open failed\n");
            st = 1;
            continue;
        }
        if (hash_fd((int)fd, dig)) {
            p2_close((int)fd);
            st = 1;
            continue;
        }
        p2_close((int)fd);
        print_digest(dig, argv[i]);
    }
    return st;
}
