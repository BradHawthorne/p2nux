// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * The account and group lookups: the file read in 128-byte pieces from the start at each call, each line gathered
 * into the function's own 256-byte buffer and split in place there. The result points into that buffer and lives
 * until the next call of the same function, as POSIX allows. A line longer than the buffer, or malformed, is skipped.
 */
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <string.h>
#include <unistd.h>
#include "ent.h"

#define ENT_LINE 256
#define GR_MEMBERS 16

struct ent_reader {
    int fd;
    unsigned at, len;
    char chunk[128];
};

/* the next whole line of the file into line (null-terminated, no newline): 1, or 0 at the end */
static int ent_next(struct ent_reader *r, char *line)
{
    unsigned n = 0;
    int over = 0;

    for (;;) {
        char c;

        if (r->at == r->len) {
            ssize_t got = read(r->fd, r->chunk, sizeof r->chunk);

            if (got <= 0) {
                if (n && !over) {
                    line[n] = 0;
                    return 1;
                }
                return 0;
            }
            r->len = (unsigned)got;
            r->at = 0;
        }
        c = r->chunk[r->at++];
        if (c == '\n') {
            if (!over) {
                line[n] = 0;
                return 1;
            }
            n = 0;
            over = 0;
            continue;
        }
        if (n == ENT_LINE - 1)
            over = 1;
        else if (!over)
            line[n++] = c;
    }
}

static struct passwd *pw_find(const char *name, uid_t uid)
{
    static char line[ENT_LINE];
    static struct passwd pw;
    struct ent_reader r = { open("/etc/passwd", O_RDONLY | O_CLOEXEC), 0, 0, { 0 } };
    struct passwd *found = 0;
    char *f[7];
    unsigned id, gid;

    if (r.fd < 0)
        return 0;
    while (!found && ent_next(&r, line)) {
        if (ent_split(line, f, 7) || ent_id(f[2], &id) || ent_id(f[3], &gid))
            continue;
        if (name ? strcmp(f[0], name) : id != uid)
            continue;
        pw = (struct passwd){ f[0], f[1], id, gid, f[4], f[5], f[6] };
        found = &pw;
    }
    close(r.fd);
    return found;
}

struct passwd *getpwnam(const char *name) { return pw_find(name, 0); }
struct passwd *getpwuid(uid_t uid) { return pw_find(0, uid); }

static struct group *gr_find(const char *name, gid_t gid)
{
    static char line[ENT_LINE];
    static char *mem[GR_MEMBERS + 1];
    static struct group gr;
    struct ent_reader r = { open("/etc/group", O_RDONLY | O_CLOEXEC), 0, 0, { 0 } };
    struct group *found = 0;
    char *f[4], *p;
    unsigned id, n;

    if (r.fd < 0)
        return 0;
    while (!found && ent_next(&r, line)) {
        if (ent_split(line, f, 4) || ent_id(f[2], &id))
            continue;
        if (name ? strcmp(f[0], name) : id != gid)
            continue;
        n = 0;
        for (p = f[3]; *p && n < GR_MEMBERS;) {
            mem[n++] = p;
            while (*p && *p != ',')
                p++;
            if (*p)
                *p++ = 0;
        }
        mem[n] = 0;
        gr = (struct group){ f[0], f[1], id, mem };
        found = &gr;
    }
    close(r.fd);
    return found;
}

struct group *getgrnam(const char *name) { return gr_find(name, 0); }
struct group *getgrgid(gid_t gid) { return gr_find(0, gid); }
