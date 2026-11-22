// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* test_libc.py's host driver: the libc's string, number and environment functions against glibc's, case by case. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../ent.h"

void *t_memcpy(void *, const void *, size_t);
void *t_memmove(void *, const void *, size_t);
void *t_memset(void *, int, size_t);
int t_memcmp(const void *, const void *, size_t);
void *t_memchr(const void *, int, size_t);
size_t t_strlen(const char *);
char *t_strcpy(char *, const char *);
char *t_strncpy(char *, const char *, size_t);
char *t_strcat(char *, const char *);
int t_strcmp(const char *, const char *);
int t_strncmp(const char *, const char *, size_t);
char *t_strchr(const char *, int);
char *t_strrchr(const char *, int);
char *t_strstr(const char *, const char *);
char *t_getenv(const char *);
unsigned long long t_strtoull(const char *, char **, int);
unsigned long t_strtoul(const char *, char **, int);
char **t_environ;
int t_errno;

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); \
    printf("\n"); } } while (0)
static int sign(int v) { return (v > 0) - (v < 0); }

static void memory(void)
{
    unsigned char a[96], b[96], c[96];
    for (size_t off = 0; off < 8; off++)
        for (size_t soff = 0; soff < 8; soff++)
            for (size_t n = 0; n < 70; n++) {
                for (int i = 0; i < 96; i++) { a[i] = (unsigned char)(i * 7 + 1); b[i] = c[i] = 0xee; }
                CHECK(t_memcpy(b + off, a + soff, n) == b + off, "memcpy ret");
                memcpy(c + off, a + soff, n);
                CHECK(!memcmp(b, c, 96), "memcpy off=%zu soff=%zu n=%zu", off, soff, n);
                for (int i = 0; i < 96; i++) b[i] = c[i] = (unsigned char)i;
                t_memmove(b + off, b + soff, n);
                memmove(c + off, c + soff, n);
                CHECK(!memcmp(b, c, 96), "memmove off=%zu soff=%zu n=%zu", off, soff, n);
                for (int i = 0; i < 96; i++) b[i] = c[i] = 0x11;
                CHECK(t_memset(b + off, 0x1a5 + (int)n, n) == b + off, "memset ret");
                memset(c + off, 0x1a5 + (int)n, n);
                CHECK(!memcmp(b, c, 96), "memset off=%zu n=%zu", off, n);
            }
    for (int i = 0; i < 96; i++) a[i] = b[i] = (unsigned char)i;
    CHECK(t_memcmp(a, b, 96) == 0, "memcmp equal");
    b[50] = 0xff;
    CHECK(sign(t_memcmp(a, b, 96)) == sign(memcmp(a, b, 96)), "memcmp below");
    CHECK(sign(t_memcmp(b, a, 96)) == sign(memcmp(b, a, 96)), "memcmp above (unsigned)");
    CHECK(t_memcmp(a, b, 50) == 0, "memcmp prefix");
    CHECK(t_memchr(a, 40, 96) == memchr(a, 40, 96) && t_memchr(a, 200, 96) == 0, "memchr");
    CHECK(t_memchr(a, 40 + 256, 96) == a + 40, "memchr takes c as unsigned char");
}

static void strings(void)
{
    static const char *words[] = { "", "a", "ab", "abc", "abd", "b", "\xe9", "abcdefghij", "aaaa", "aab" };
    char d[64], e[64];
    size_t nw = sizeof words / sizeof *words;
    for (size_t i = 0; i < nw; i++) {
        CHECK(t_strlen(words[i]) == strlen(words[i]), "strlen %s", words[i]);
        for (size_t j = 0; j < nw; j++) {
            CHECK(sign(t_strcmp(words[i], words[j])) == sign(strcmp(words[i], words[j])), "strcmp %zu %zu", i, j);
            for (size_t n = 0; n < 6; n++)
                CHECK(sign(t_strncmp(words[i], words[j], n)) == sign(strncmp(words[i], words[j], n)),
                      "strncmp %zu %zu %zu", i, j, n);
            CHECK(t_strstr(words[i], words[j]) == strstr(words[i], words[j]), "strstr %zu %zu", i, j);
            strcpy(d, words[i]); strcpy(e, words[i]);
            CHECK(t_strcat(d, words[j]) == d && !strcmp(d, strcat(e, words[j])), "strcat");
        }
        memset(d, 'x', sizeof d); memset(e, 'x', sizeof e);
        CHECK(t_strcpy(d, words[i]) == d && !memcmp(d, strcpy(e, words[i]), sizeof d), "strcpy");
        for (size_t n = 0; n < 14; n++) {
            memset(d, 'x', sizeof d); memset(e, 'x', sizeof e);
            t_strncpy(d, words[i], n); strncpy(e, words[i], n);
            CHECK(!memcmp(d, e, sizeof d), "strncpy %s %zu", words[i], n);
        }
        for (int c = 0; c < 256; c += 17) {
            CHECK(t_strchr(words[i], c) == strchr(words[i], c), "strchr %zu %d", i, c);
            CHECK(t_strrchr(words[i], c) == strrchr(words[i], c), "strrchr %zu %d", i, c);
        }
        CHECK(t_strchr(words[i], 0) == words[i] + strlen(words[i]), "strchr nul");
        CHECK(t_strchr("aXbX", 'X' + 256) == strchr("aXbX", 'X' + 256), "strchr takes c as char");
    }
}

static void numbers(void)
{
    /* the limits are made here, not written out: the largest value, one past it, a run of nines, its negation */
    static char max[32], past[32], nines[32], negmax[40];
    snprintf(max, sizeof max, "%llu", ~0ULL);
    memcpy(past, max, sizeof max);
    past[strlen(past) - 1]++;
    memset(nines, '9', 23);
    snprintf(negmax, sizeof negmax, "-%s", max);
    const char *in[] = { "0", "1", "42", "  42", "\t\n+7x", "-1", "-0", max, past, nines, "0x1F", "0X1f", "0x",
        "0xg", "017", "08", "0", "", "   ", "-", "+", "z", "4294967295", "4294967296", "-4294967295", negmax, "1_0" };
    static const int bases[] = { 10, 0, 16, 8, 2, 36 };
    for (size_t i = 0; i < sizeof in / sizeof *in; i++)
        for (size_t b = 0; b < sizeof bases / sizeof *bases; b++) {
            char *e1, *e2;
            errno = 0; t_errno = 0;
            unsigned long long v1 = t_strtoull(in[i], &e1, bases[b]);
            int er1 = t_errno;
            unsigned long long v2 = strtoull(in[i], &e2, bases[b]);
            int er2 = errno;
            CHECK(v1 == v2 && e1 == e2 && (er1 == ERANGE) == (er2 == ERANGE),
                  "strtoull('%s', %d): %llu end+%td errno %d, glibc %llu end+%td errno %d", in[i], bases[b], v1,
                  e1 - in[i], er1, v2, e2 - in[i], er2);
            errno = 0; t_errno = 0;
            unsigned long u1 = t_strtoul(in[i], &e1, bases[b]);
            er1 = t_errno;
            unsigned long u2 = strtoul(in[i], &e2, bases[b]);
            er2 = errno;
            CHECK(u1 == u2 && e1 == e2 && (er1 == ERANGE) == (er2 == ERANGE),
                  "strtoul('%s', %d): %lu, glibc %lu", in[i], bases[b], u1, u2);
        }
    t_errno = 0;
    CHECK(t_strtoull("5", 0, 1) == 0 && t_errno == EINVAL, "strtoull base 1");
}

static void environment(void)
{
    char *env[] = { "A=1", "AB=two", "EMPTY=", "X=a=b", 0 };
    t_environ = env;
    CHECK(!strcmp(t_getenv("A"), "1") && !strcmp(t_getenv("AB"), "two"), "getenv");
    CHECK(!strcmp(t_getenv("EMPTY"), "") && !strcmp(t_getenv("X"), "a=b"), "getenv empty, inner =");
    CHECK(!t_getenv("B") && !t_getenv("") && !t_getenv("A=") && !t_getenv("ABC"), "getenv missing");
    t_environ = 0;
    CHECK(!t_getenv("A"), "getenv without an environment");
}

static void entries(void)
{
    char line[] = "root:x:0:0:root:/root:/bin/sh";
    char *f[7];
    unsigned v;
    CHECK(ent_split(line, f, 7) == 0 && !strcmp(f[0], "root") && !strcmp(f[5], "/root") && !strcmp(f[6], "/bin/sh"),
          "split passwd");
    char empty[] = "user::1000:1000:::";
    CHECK(ent_split(empty, f, 7) == 0 && !strcmp(f[1], "") && !strcmp(f[4], "") && !strcmp(f[6], ""), "empty fields");
    char few[] = "a:b:c", many[] = "a:b:c:d:e", grp[] = "wheel:x:10:root,user\n";
    CHECK(ent_split(few, f, 4) == -1 && ent_split(many, f, 4) == -1, "field counts");
    CHECK(ent_split(grp, f, 4) == 0 && !strcmp(f[3], "root,user"), "split group, newline");
    CHECK(ent_id("0", &v) == 0 && v == 0 && ent_id("4294967295", &v) == 0 && v == 4294967295u, "ids");
    CHECK(ent_id("", &v) == -1 && ent_id("4294967296", &v) == -1 && ent_id("1x", &v) == -1 &&
          ent_id("-1", &v) == -1, "bad ids");
}

int main(void)
{
    memory();
    strings();
    numbers();
    environment();
    entries();
    printf(fails ? "driver: %d failed\n" : "driver: ok\n", fails);
    return !!fails;
}
