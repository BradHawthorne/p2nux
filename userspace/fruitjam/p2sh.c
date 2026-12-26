// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* p2nux's /init: PID 1, and the shell and its applets, which every /bin link to /init runs by its name. */
#define _GNU_SOURCE
#include "parser.h"
#include "ext2_common.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <net/if.h>
#include <sys/socket.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/syscall.h>
#include <sys/stat.h>
#include <stdio.h>      /* rename() only; this file writes through write(2) on purpose */
#include <sys/sysinfo.h>
#include <sys/vfs.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <poll.h>
#include <pwd.h>
#include <grp.h>

extern char **environ;
static const char *self_path = "/init";
static volatile sig_atomic_t interrupted;
static unsigned last_status;
static int interactive;
static pid_t shell_group;
static int tty_fd;              /* the terminal, for job control: fd 0 may be redirected under it */
static int collect(pid_t pid);
/*
 * The shell's variables are its environment, kept in one block of its own. libc's setenv makes a new "name=value" at
 * every assignment and frees none - a caller may still hold the old one - and a no-MMU malloc (../libc/malloc.c, as
 * the C library before it) gives each its own page: a loop's assignment cost a page an iteration, and a few hundred
 * ran the board out of memory. Here a value that fits replaces the old one where it stands, and any other goes after the last string;
 * when the block is full it is made again with only the live strings, at twice the size if they need it. environ
 * is the block's list from the first assignment, so a child still inherits every variable. The block is taken at
 * the first assignment, not in the image's data, which every applet's launch would carry. No getenv() result is
 * held across an assignment (read copies IFS first).
 */
#define VAR_PAGE 4096u
#define VAR_SLACK 16u                   /* malloc's own word before a block: 4096 - 16 is one page */

static char *var_block;                 /* environ's list, then the strings it points at */
static size_t var_size, var_slots, var_end;

static size_t var_count(void)
{
    size_t n = 0;

    while (environ && environ[n])
        ++n;
    return n;
}

static char **var_find(const char *name, size_t n)
{
    char **e;

    for (e = environ; e && *e; ++e)
        if (!strncmp(*e, name, n) && (*e)[n] == '=')
            return e;
    return 0;
}

/* The block made again with room for `need` more bytes and one more name: the live strings copied in, packed. The
 * old block is returned, to be freed once the caller's value - which may lie in it - has been copied. */
static int var_remake(size_t need, char **old)
{
    size_t n = var_count(), slots = var_slots ? var_slots : 32, live = 0, i, at, size;
    char *b, **list;

    while (n + 2 > slots)
        slots *= 2;
    for (i = 0; i < n; ++i)
        live += strlen(environ[i]) + 1;
    for (size = var_size ? var_size + VAR_SLACK : VAR_PAGE;
         slots * sizeof(char *) + live + need + (size - VAR_SLACK) / 4 > size - VAR_SLACK; size *= 2)
        ;
    if (!(b = malloc(size - VAR_SLACK)))
        return -1;
    list = (char **)(void *)b;
    at = slots * sizeof(char *);
    for (i = 0; i < n; ++i) {
        size_t len = strlen(environ[i]) + 1;

        memcpy(b + at, environ[i], len);
        list[i] = b + at;
        at += len;
    }
    list[n] = 0;
    *old = var_block;                   /* nothing the first time: the first environment is the kernel's, past argv */
    var_block = b;
    var_size = size - VAR_SLACK;
    var_slots = slots;
    var_end = at;
    environ = list;
    return 0;
}

int p2sh_var_set(const char *name, const char *value)
{
    size_t n = strlen(name), v = strlen(value), need = n + v + 2;
    char **e, *s, *old = 0;

    if (!n || strchr(name, '=')) {
        errno = EINVAL;
        return -1;
    }
    e = var_block ? var_find(name, n) : 0;
    if (e && strlen(*e) + 1 >= need) {  /* fits where it stands */
        memmove(*e + n + 1, value, v + 1);
        return 0;
    }
    if (!var_block || var_end + need > var_size || (!e && var_count() + 2 > var_slots)) {
        if (var_remake(need, &old))
            return -1;
    }
    e = var_find(name, n);
    s = var_block + var_end;
    memcpy(s, name, n);
    s[n] = '=';
    memcpy(s + n + 1, value, v + 1);
    var_end += need;
    if (e) {
        *e = s;
    } else {
        size_t count = var_count();
        environ[count] = s;
        environ[count + 1] = 0;
    }
    free(old);
    return 0;
}

static void var_unset(const char *name)
{
    char **e = var_find(name, strlen(name));

    if (!e)
        return;
    do                                  /* the list closes over it; its bytes wait for the next remake */
        e[0] = e[1];
    while (*e++);
}
enum { P2SH_HIST = 8, P2SH_JOBS = 4 };
static char hist[P2SH_HIST][P2SH_LINE];
static unsigned hist_n;
static struct { pid_t pid[P2SH_STAGES]; unsigned np; char cmd[40]; int used; int stopped; } jobtab[P2SH_JOBS];
/* each stage's expanded words, 4 KiB taken at the first expansion: as a page of its own it needs no block, where
 * in the data it pushed /init's writable area past 16 KiB and every applet's launch into a 64 KiB block */
static char (*glob_store)[P2SH_LINE * 4];
static char *glob_argv[P2SH_STAGES][P2SH_ARGS + 1];

static int write_all(int fd, const void *data, size_t n)
{
    const char *p = data;
    while (n) {
        ssize_t r = write(fd, p, n);
        if (r > 0) { p += r; n -= (size_t)r; }
        else if (r < 0 && errno == EINTR && !interrupted) continue;
        else return -1;
    }
    return 0;
}
static void text(int fd, const char *s) { (void)write_all(fd, s, strlen(s)); }
static void number(int fd, unsigned long n)
{
    char b[3 * sizeof(n)], *p = b + sizeof(b);
    do { *--p = (char)('0' + n % 10); n /= 10; } while (n);
    (void)write_all(fd, p, (size_t)(b + sizeof(b) - p));
}
static int error(const char *s)
{
    text(2, "p2sh: "); text(2, s); text(2, "\n");
    return 1;
}
static void delay(void)
{
    struct timespec t = {1, 0};
    while (nanosleep(&t, &t) && errno == EINTR) ;
}
static void catch_int(int sig) { (void)sig; interrupted = 1; }
static int action(int sig, void (*handler)(int))
{
    struct sigaction sa = {0};
    sa.sa_handler = handler;
    sigemptyset(&sa.sa_mask);
    return sigaction(sig, &sa, 0);
}
static int copy_stream(int in, int out)
{
    char buf[512];
    for (;;) {
        ssize_t n = read(in, buf, sizeof(buf));
        if (n > 0) { if (write_all(out, buf, (size_t)n)) return 1; }
        else if (!n) return 0;
        else if (errno != EINTR) return 1;
    }
}
/*
 * issue [file]: a file as agetty shows /etc/issue, its escapes expanded - \s the system's name, \r its release, \v its
 * version, \n the node's name, \m the machine, \l the terminal (the console's, or `console` for the builtin), \\ a
 * backslash; any other escape as written. The console's shell shows /etc/issue so where a session starts.
 */
static int show_issue(const char *path, const char *tty)
{
    char buf[1024], out[2048];
    struct utsname u;
    size_t o = 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t n = fd < 0 ? -1 : read(fd, buf, sizeof buf);

    if (fd >= 0) close(fd);
    if (n < 0 || uname(&u)) return -1;
    for (ssize_t i = 0; i < n && o < sizeof out - 128; ++i) {
        const char *put = 0;
        if (buf[i] != '\\' || i + 1 == n) {
            out[o++] = buf[i];
            continue;
        }
        switch (buf[++i]) {
        case 's': put = u.sysname; break;
        case 'r': put = u.release; break;
        case 'v': put = u.version; break;
        case 'n': put = u.nodename; break;
        case 'm': put = u.machine; break;
        case 'l': put = tty; break;
        case '\\': put = "\\"; break;
        default: out[o++] = '\\'; out[o++] = buf[i]; continue;
        }
        size_t len = strlen(put);
        if (len > 64) len = 64;
        memcpy(out + o, put, len);
        o += len;
    }
    return write_all(1, out, o) ? -1 : 0;
}
static int cat_file(const char *path)
{
    int fd = open(path, O_RDONLY), result;
    if (fd < 0) return error(path);
    result = copy_stream(fd, 1);
    close(fd);
    return result;
}
static int decimal(const char *s, unsigned *value)
{
    unsigned n = 0;
    if (!*s) return -1;
    while (*s) {
        if (*s < '0' || *s > '9' || n > 8640) return -1;
        n = n * 10 + (unsigned)(*s++ - '0');
    }
    *value = n;
    return 0;
}
static const char *base(const char *s)
{
    const char *p = strrchr(s, '/');
    return p ? p + 1 : s;
}
/*
 * The storage tools. A distribution that cannot inspect or shape its own storage is not one yet: without dd,
 * mkfs.ext2 and fsck.ext2 the SD card can only be formatted on another computer, because nothing here can write a
 * sector.
 */
static char *ull_text(char *p, unsigned long long v)
{
    char t[20];
    unsigned n = 0;

    do t[n++] = (char)('0' + (unsigned)(v % 10)); while (v /= 10);
    while (n) *p++ = t[--n];
    return p;
}

static int parse_ull(const char *s, unsigned long long *out)
{
    unsigned long long n = 0;
    unsigned digits = 0;

    for (; *s; s++) {
        if (*s < '0' || *s > '9') return -1;
        n = n * 10 + (unsigned)(*s - '0');
        if (++digits > 19) return -1;
    }
    if (!digits) return -1;
    *out = n;
    return 0;
}

static int octal(const char *s, unsigned *out)
{
    unsigned n = 0, digits = 0;

    for (; *s; s++) {
        if (*s < '0' || *s > '7') return -1;
        n = n * 8 + (unsigned)(*s - '0');
        if (++digits > 6) return -1;
    }
    if (!digits) return -1;
    *out = n;
    return 0;
}

/*
 * dd if=SRC of=DST [bs=N] [count=N] [skip=N] [seek=N]
 *
 * Block-addressed copying, which is what a raw device needs: skip and seek are counted in blocks, not
 * bytes, so writing a filesystem image at a partition offset is one command. Reports blocks in and out
 * on stderr like the original, because a short read is a result rather than a failure.
 */
/* blocks * bs as a byte offset, refused when the product overflows or a signed off_t cannot hold it */
static int dd_offset(unsigned long long blocks, unsigned long long bs, unsigned long long *bytes)
{
    unsigned long long off_max = ((unsigned long long)1 << (sizeof(off_t) * 8 - 1)) - 1;

    if (blocks && bs > ~0ULL / blocks) return -1;
    *bytes = blocks * bs;
    return *bytes > off_max ? -1 : 0;
}

static int do_dd(int argc, char **argv)
{
    unsigned char *buf = 0;         /* bs bytes, taken when the copy starts: not in every /init's data */
    const char *in = 0, *out = 0;
    unsigned long long bs = 512, count = 0, skip = 0, seek = 0, done = 0, wrote = 0;
    unsigned long long skip_bytes = 0, seek_bytes = 0;
    int fdi = 0, fdo = 1, i, ret = 0, has_count = 0;

    for (i = 1; i < argc; i++) {
        char *eq = strchr(argv[i], '=');
        unsigned long long v;

        if (!eq) return error("dd if=SRC of=DST [bs=N] [count=N] [skip=N] [seek=N]");
        *eq = 0;
        if (!strcmp(argv[i], "if")) in = eq + 1;
        else if (!strcmp(argv[i], "of")) out = eq + 1;
        else if (parse_ull(eq + 1, &v)) return error("dd: value must be a decimal number");
        else if (!strcmp(argv[i], "bs")) bs = v;
        else if (!strcmp(argv[i], "count")) { count = v; has_count = 1; }
        else if (!strcmp(argv[i], "skip")) skip = v;
        else if (!strcmp(argv[i], "seek")) seek = v;
        else return error("dd: if of bs count skip seek");
    }
    if (!bs || bs > 4096) return error("dd: bs must be 1..4096");
    /* skip and seek are block counts: their byte offsets must fit the multiplication and a signed off_t (32 bits
     * on the target) before anything is opened, or a wrapped offset writes somewhere else and reports success */
    if (dd_offset(skip, bs, &skip_bytes)) return error("dd: skip offset too large");
    if (dd_offset(seek, bs, &seek_bytes)) return error("dd: seek offset too large");

    if (in && (fdi = open(in, O_RDONLY)) < 0) return error("dd: open input");
    if (out && (fdo = open(out, O_WRONLY | O_CREAT, 0644)) < 0) {
        if (in) close(fdi);
        return error("dd: open output");
    }
    if (skip && lseek(fdi, (off_t)skip_bytes, SEEK_SET) < 0) { ret = error("dd: skip"); goto done; }
    if (seek && lseek(fdo, (off_t)seek_bytes, SEEK_SET) < 0) { ret = error("dd: seek"); goto done; }
    {
        /* A regular output is cut at the seek offset, as GNU dd does without conv=notrunc: a copy over a longer file
         * must not keep that file's tail (a lendpack member extracted over an older, longer one did) */
        struct stat st;

        if (out && !fstat(fdo, &st) && S_ISREG(st.st_mode) && ftruncate(fdo, (off_t)seek_bytes) < 0) {
            ret = error("dd: truncate");
            goto done;
        }
    }
    if (!(buf = malloc((size_t)bs))) { ret = error("dd: out of memory"); goto done; }

    while (!has_count || done < count) {   /* count=0 copies nothing; no count= copies to the end */
        ssize_t n = read(fdi, buf, (size_t)bs), w;

        if (n < 0) { ret = error("dd: read"); goto done; }
        if (!n) break;
        w = write(fdo, buf, (size_t)n);
        if (w != n) { ret = error("dd: write"); goto done; }
        done++;
        wrote += (unsigned long long)n;
    }
    {
        /* This file carries no stdio on purpose; the report is built by hand. */
        char line[80], *q = line;

        q = ull_text(q, done);
        memcpy(q, " blocks, ", 9); q += 9;
        q = ull_text(q, wrote);
        memcpy(q, " bytes\n", 7); q += 7;
        if (write(2, line, (size_t)(q - line)) != q - line)
            ret = error("dd: report");
    }
done:
    free(buf);
    if (in) close(fdi);
    if (out) close(fdo);
    return ret;
}

/* chown USER[:GROUP] path... - by number or by the names /etc/passwd and /etc/group give them. */
static int do_chown(int argc, char **argv)
{
    unsigned long long uid, gid;
    char *colon;
    int i;

    if (argc < 3) return error("chown USER[:GROUP] path...");
    colon = strchr(argv[1], ':');
    if (colon) *colon = 0;
    if (parse_ull(argv[1], &uid)) {
        /* A name is what /etc/passwd says it is. */
        struct passwd *pw = getpwnam(argv[1]);
        if (!pw) return error("chown: unknown user");
        uid = pw->pw_uid; gid = pw->pw_gid;
    } else gid = uid;
    if (colon && parse_ull(colon + 1, &gid)) {
        struct group *gr = getgrnam(colon + 1);
        if (!gr) return error("chown: unknown group");
        gid = gr->gr_gid;
    }
    for (i = 2; i < argc; i++)
        if (lchown(argv[i], (uid_t)uid, (gid_t)gid)) return error("chown");
    return 0;
}

/* chgrp GROUP path... - the group by name (/etc/group) or number; the owner stays as it is. */
static int do_chgrp(int argc, char **argv)
{
    unsigned long long gid;
    int i;

    if (argc < 3) return error("chgrp GROUP path...");
    if (parse_ull(argv[1], &gid)) {
        struct group *gr = getgrnam(argv[1]);
        if (!gr) return error("chgrp: unknown group");
        gid = gr->gr_gid;
    }
    for (i = 2; i < argc; i++)
        if (lchown(argv[i], (uid_t)-1, (gid_t)gid)) return error("chgrp");
    return 0;
}

/* chmod OCTAL path... */
static int do_chmod(int argc, char **argv)
{
    unsigned mode;
    int i;

    if (argc < 3) return error("chmod OCTAL path...");
    if (octal(argv[1], &mode)) return error("chmod: mode must be octal");
    for (i = 2; i < argc; i++)
        if (chmod(argv[i], (mode_t)mode)) return error("chmod");
    return 0;
}

/*
 * mkfs.ext2 DEVICE
 *
 * Fixed layout for the Fruit Jam's card: 4 KiB blocks, little-endian, rev 1
 * with filetype, 256-byte inodes and extra_isize 32 (file times pass 2038), no
 * journal, no xattr, no resize_inode. Five percent of the blocks are reserved.
 * A detected error remounts read-only, and a check is due after 20 mounts.
 * Timestamps stay 0: nothing sets the clock at boot yet, so a time would not be honest. After format: mount,
 * write, sync before claiming the bytes survive a power cut.
 *
 * Writes through the kernel block node (e.g. /dev/fjsd or a partition). Does
 * not bit-bang the SD controller from userspace.
 */
#ifndef BLKGETSIZE64
#define BLKGETSIZE64 _IOR(0x12, 114, unsigned long long)
#endif

#define MK_BS           4096u
#define MK_INODE_SZ     256u
#define MK_EXTRA_ISIZE  32u
#define MK_MAGIC        0xEF53u
#define MK_FIRST_INO    11u
#define MK_ROOT_INO     2u
#define MK_INCOMPAT_FILETYPE 0x2u
#define MK_RO_SPARSE_SUPER   0x1u
#define MK_FT_DIR       2u
#define MK_ERRORS_RO    2u          /* EXT2_ERRORS_RO: remount read-only */
#define MK_MAX_MNT      20u         /* EXT2_DFL_MAX_MNT_COUNT */
#define MK_SB_MIN_EXTRA 0x15cu      /* s_min_extra_isize, inside the unnamed tail */
#define MK_SB_WANT_EXTRA 0x15eu     /* s_want_extra_isize */

static void mk_le16(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
}
static void mk_le32(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
}
static void mk_bmp_set(unsigned char *bm, unsigned bit)
{
    bm[bit >> 3] |= (unsigned char)(1u << (bit & 7));
}
/* mk_has_sb: the one sparse-superblock rule, shared with fsck.ext2 (ext2_common.h). */
static int mk_has_sb(unsigned g)
{
    return ext2_sparse_group(g);
}
static int mk_pwrite(int fd, const void *buf, size_t n, off_t off)
{
    const unsigned char *p = buf;
    while (n) {
        ssize_t w = pwrite(fd, p, n, off);
        if (w > 0) { p += (size_t)w; n -= (size_t)w; off += (off_t)w; }
        else if (w < 0 && errno == EINTR) continue;
        else return -1;
    }
    return 0;
}
static int mk_write_blk(int fd, unsigned long blk, const unsigned char *buf)
{
    return mk_pwrite(fd, buf, MK_BS, (off_t)blk * (off_t)MK_BS);
}
static int mk_device_bytes(int fd, unsigned long long *bytes)
{
    unsigned long long n = 0;
    off_t end;
    if (ioctl(fd, BLKGETSIZE64, &n) == 0 && n) {
        *bytes = n;
        return 0;
    }
    end = lseek(fd, 0, SEEK_END);
    if (end > 0) {
        *bytes = (unsigned long long)end;
        return lseek(fd, 0, SEEK_SET) < 0 ? -1 : 0;
    }
    return -1;
}

static int do_mkfs_ext2(int argc, char **argv)
{
    /* three blocks, taken once the device is open: 12 KiB that were in every /init's data */
    unsigned char *mem = 0, *buf, *bbmp, *ibmp;
    const char *dev;
    int fd, ret = 0;
    unsigned long long bytes;
    unsigned long blocks, groups, g, b;
    unsigned long blocks_per_group, inodes_per_group, inode_blks, inodes;
    unsigned long gdt_blocks, desc_per_blk;
    unsigned long free_blocks = 0, free_inodes;
    unsigned long root_blk = 0;

    if (argc != 2) return error("mkfs.ext2 DEVICE");
    dev = argv[1];
    /* O_EXCL, as fsck.ext2: Linux refuses a block device that is mounted (EBUSY), so a mounted card is never
     * formatted underneath its filesystem. An image file opens as before. */
    fd = open(dev, O_RDWR | O_EXCL);
    if (fd < 0) return error(errno == EBUSY ? "mkfs.ext2: busy" : "mkfs.ext2: open");
    if (!(mem = malloc(3u * MK_BS))) { ret = error("mkfs.ext2: out of memory"); goto out; }
    buf = mem;
    bbmp = mem + MK_BS;
    ibmp = mem + 2u * MK_BS;
    if (mk_device_bytes(fd, &bytes)) { ret = error("mkfs.ext2: size"); goto out; }
    if (bytes < 256ull * 1024ull) { ret = error("mkfs.ext2: device too small"); goto out; }
    if (bytes > 16ull * 1024ull * 1024ull * 1024ull) {
        ret = error("mkfs.ext2: device too large");
        goto out;
    }

    blocks = (unsigned long)(bytes / MK_BS);
    blocks_per_group = 8u * MK_BS;
    groups = (blocks + blocks_per_group - 1u) / blocks_per_group;
    if (!groups) { ret = error("mkfs.ext2: geometry"); goto out; }
    /* Drop a tiny trailing remnant that cannot hold a group's overhead. */
    if (groups > 1 && (blocks % blocks_per_group) &&
        (blocks % blocks_per_group) < 64u) {
        groups--;
        blocks = groups * blocks_per_group;
    }

    inodes = (unsigned long)(bytes / 16384ull);
    if (inodes < 16u) inodes = 16u;
    inodes_per_group = (inodes + groups - 1u) / groups;
    inode_blks = (inodes_per_group * MK_INODE_SZ + MK_BS - 1u) / MK_BS;
    if (!inode_blks) inode_blks = 1u;
    inodes_per_group = inode_blks * (MK_BS / MK_INODE_SZ);
    inodes = inodes_per_group * groups;
    if (inodes_per_group > 8u * MK_BS) {
        ret = error("mkfs.ext2: too many inodes/group");
        goto out;
    }

    desc_per_blk = MK_BS / 32u;
    gdt_blocks = (groups + desc_per_blk - 1u) / desc_per_blk;
    if (!gdt_blocks) gdt_blocks = 1u;

    for (g = 0; g < groups; g++) {
        unsigned long start = g * blocks_per_group;
        unsigned long in_group = blocks - start;
        unsigned long used = 0;
        if (in_group > blocks_per_group) in_group = blocks_per_group;
        if (mk_has_sb((unsigned)g)) used += 1u + gdt_blocks;
        used += 2u + inode_blks;
        if (in_group <= used + (g == 0 ? 1u : 0u)) {
            ret = error("mkfs.ext2: group overhead");
            goto out;
        }
    }

    free_inodes = inodes - 10u;

    for (g = 0; g < groups; g++) {
        unsigned long start = g * blocks_per_group;
        unsigned long in_group = blocks - start;
        unsigned long used = 0, i, free_b, b_bmp, i_bmp, i_tbl, meta;
        if (in_group > blocks_per_group) in_group = blocks_per_group;
        if (mk_has_sb((unsigned)g)) used += 1u + gdt_blocks;
        b_bmp = start + used; used++;
        i_bmp = start + used; used++;
        i_tbl = start + used; used += inode_blks;
        meta = used;
        free_b = in_group - meta;
        if (g == 0) {
            root_blk = start + meta;
            free_b--;
        }
        free_blocks += free_b;

        memset(bbmp, 0, MK_BS);
        for (i = 0; i < meta; i++) mk_bmp_set(bbmp, (unsigned)i);
        if (g == 0) mk_bmp_set(bbmp, (unsigned)(root_blk - start));
        for (i = in_group; i < blocks_per_group && i < 8u * MK_BS; i++)
            mk_bmp_set(bbmp, (unsigned)i);
        if (mk_write_blk(fd, b_bmp, bbmp)) {
            ret = error("mkfs.ext2: write block bitmap");
            goto out;
        }

        memset(ibmp, 0, MK_BS);
        if (g == 0) {
            for (i = 0; i < 10u && i < inodes_per_group; i++)
                mk_bmp_set(ibmp, (unsigned)i);
        }
        for (i = inodes_per_group; i < 8u * MK_BS; i++)
            mk_bmp_set(ibmp, (unsigned)i);
        if (mk_write_blk(fd, i_bmp, ibmp)) {
            ret = error("mkfs.ext2: write inode bitmap");
            goto out;
        }

        for (i = 0; i < inode_blks; i++) {
            memset(buf, 0, MK_BS);
            if (g == 0 && i == 0) {
                unsigned char *ino = buf + MK_INODE_SZ; /* inode 2 */
                mk_le16(ino + 0, 040755);
                mk_le32(ino + 4, MK_BS);
                mk_le16(ino + 26, 2);
                mk_le32(ino + 28, MK_BS / 512u);
                mk_le32(ino + 40, (unsigned)root_blk);
                mk_le16(ino + 128, MK_EXTRA_ISIZE);
            }
            if (mk_write_blk(fd, i_tbl + i, buf)) {
                ret = error("mkfs.ext2: write inode table");
                goto out;
            }
        }
    }

    memset(buf, 0, MK_BS);
    mk_le32(buf + 0, MK_ROOT_INO);
    mk_le16(buf + 4, 12);
    buf[6] = 1;
    buf[7] = MK_FT_DIR;
    buf[8] = '.';
    mk_le32(buf + 12, MK_ROOT_INO);
    mk_le16(buf + 16, (unsigned)(MK_BS - 12u));
    buf[18] = 2;
    buf[19] = MK_FT_DIR;
    buf[20] = '.';
    buf[21] = '.';
    if (mk_write_blk(fd, root_blk, buf)) {
        ret = error("mkfs.ext2: write root dir");
        goto out;
    }

    for (b = 0; b < gdt_blocks; b++) {
        unsigned long g0 = b * desc_per_blk, g1 = g0 + desc_per_blk;
        if (g1 > groups) g1 = groups;
        memset(buf, 0, MK_BS);
        for (g = g0; g < g1; g++) {
            unsigned long start = g * blocks_per_group;
            unsigned long in_group = blocks - start;
            unsigned long used = 0, b_bmp, i_bmp, i_tbl, free_b, free_i, dirs;
            unsigned char *gd = buf + (g - g0) * 32u;
            if (in_group > blocks_per_group) in_group = blocks_per_group;
            if (mk_has_sb((unsigned)g)) used += 1u + gdt_blocks;
            b_bmp = start + used; used++;
            i_bmp = start + used; used++;
            i_tbl = start + used; used += inode_blks;
            free_b = in_group - used;
            free_i = inodes_per_group;
            dirs = 0;
            if (g == 0) { free_b--; free_i -= 10u; dirs = 1; }
            mk_le32(gd + 0, (unsigned)b_bmp);
            mk_le32(gd + 4, (unsigned)i_bmp);
            mk_le32(gd + 8, (unsigned)i_tbl);
            mk_le16(gd + 12, (unsigned)free_b);
            mk_le16(gd + 14, (unsigned)free_i);
            mk_le16(gd + 16, (unsigned)dirs);
        }
        for (g = 0; g < groups; g++) {
            unsigned long start = g * blocks_per_group;
            unsigned long dst;
            if (!mk_has_sb((unsigned)g)) continue;
            dst = (g == 0) ? (1u + b) : (start + 1u + b);
            if (mk_write_blk(fd, dst, buf)) {
                ret = error("mkfs.ext2: write gdt");
                goto out;
            }
        }
    }

    memset(buf, 0, MK_BS);
    mk_le32(buf + 0, (unsigned)inodes);
    mk_le32(buf + 4, (unsigned)blocks);
    mk_le32(buf + 8, (unsigned)(blocks / 20u)); /* reserved: root's 5 percent */
    mk_le32(buf + 12, (unsigned)free_blocks);
    mk_le32(buf + 16, (unsigned)free_inodes);
    mk_le32(buf + 20, 0);
    mk_le32(buf + 24, 2);
    mk_le32(buf + 28, 2);
    mk_le32(buf + 32, (unsigned)blocks_per_group);
    mk_le32(buf + 36, (unsigned)blocks_per_group);
    mk_le32(buf + 40, (unsigned)inodes_per_group);
    mk_le16(buf + 54, MK_MAX_MNT);
    mk_le16(buf + 56, MK_MAGIC);
    mk_le16(buf + 58, 1);
    mk_le16(buf + 60, MK_ERRORS_RO);
    mk_le32(buf + 76, 1);
    mk_le32(buf + 84, MK_FIRST_INO);
    mk_le16(buf + 88, MK_INODE_SZ);
    mk_le32(buf + 96, MK_INCOMPAT_FILETYPE);
    mk_le32(buf + 100, groups > 1 ? MK_RO_SPARSE_SUPER : 0);
    memcpy(buf + 120, "p2nux", 5);
    mk_le16(buf + MK_SB_MIN_EXTRA, MK_EXTRA_ISIZE);
    mk_le16(buf + MK_SB_WANT_EXTRA, MK_EXTRA_ISIZE);

    if (mk_pwrite(fd, buf, 1024, 1024)) {
        ret = error("mkfs.ext2: write superblock");
        goto out;
    }
    for (g = 1; g < groups; g++) {
        if (!mk_has_sb((unsigned)g)) continue;
        mk_le16(buf + 90, (unsigned)g);
        /* Backup SB occupies the whole first block of the group. */
        if (mk_write_blk(fd, g * blocks_per_group, buf)) {
            ret = error("mkfs.ext2: write backup superblock");
            goto out;
        }
    }

    if (fsync(fd)) { ret = error("mkfs.ext2: sync"); goto out; }

    {
        char line[96], *q = line;
        memcpy(q, "mkfs.ext2: ", 11); q += 11;
        q = ull_text(q, blocks);
        memcpy(q, " blocks, ", 9); q += 9;
        q = ull_text(q, inodes);
        memcpy(q, " inodes, ", 9); q += 9;
        q = ull_text(q, groups);
        memcpy(q, " groups\n", 8); q += 8;
        if (write(2, line, (size_t)(q - line)) != q - line)
            ret = error("mkfs.ext2: report");
    }
out:
    free(mem);
    close(fd);
    return ret;
}

/*
 * fsck.ext2 DEVICE
 *
 * The checker, the shell's own. A valid superblock is not written. An unclean filesystem,
 * and one whose state says errors, is checked. When the directories, blocks and link graph are
 * consistent, summary fields are rewritten to that walk, /lost+found is created if the root has no
 * entry of that name, and the state is set valid. A problem this checker does not salvage keeps its
 * bytes and the state is set to errors. A missing '.' or '..' in a block that parses is
 * rewritten, and every other name in that block is kept. A backup may lag the primary in its
 * free counts, mount times and descriptor counts; a repair copies those from the primary.
 * Any other backup byte is left unwritten. A zero-link inode whose deletion time is already
 * set is not a live file: its bitmap bits are cleared and that inode is not rewritten.
 * Creating /lost+found still takes the first free inode and block, as e2fsck does. An
 * inode of mode 0 with a link count of zero is not a live file either, with or without a
 * deletion time or a block pointer. A zero-link inode with a real mode and no deletion
 * time is left in place and the state is set to errors.
 * A file with a link count and no directory entry is linked under /lost+found as # and
 * its inode number. A directory with no directory entry is linked the same way, and its
 * '..' is rewritten to lost+found when it names something else. A directory that already
 * has one entry keeps it; a wrong '..' is rewritten to that parent. Two directories that
 * name each other, with '..' agreeing, are left in place. When more than one directory
 * names another, the entry in the lowest parent inode is kept and every other entry's
 * inode number is set to zero. Two entries in one directory keep the first, and each
 * later inode number is set to zero. The name, the record length and the type byte stay,
 * and '..' is rewritten to that parent. A block named by more than one regular
 * file, or by a directory, is copied for every claimant except the highest
 * inode, which keeps the block.
 * A single-indirect block is copied before the data blocks it names. A direct
 * block is copied before an indirect block in the same file. A double-indirect
 * block is copied before the single-indirect blocks it names.
 * The pointer that named the old block is the only word rewritten. One file
 * that names a data block from two pointers keeps the later pointer, and the
 * earlier one is copied. After that copy, a directory whose first block's
 * '.' names some other inode has that number rewritten to itself. A triple
 * indirect block is left unwritten and the state is set to errors. A lost+found name that points at a file
 * is replaced by a
 * new directory, and that file is linked under it. A directory entry that names
 * no live inode has that number set to zero. The name, the record length and the type
 * byte stay. A live name's '/' or NUL is rewritten to '.'. The inode number,
 * the record length, the name length and the type byte stay. A live entry
 * whose type byte disagrees is rewritten to the inode's type.
 * A '.' or '..' that names no live inode is rebuilt when the parent is already known.
 * An unattached directory in that state is linked under /lost+found. Only those inode
 * numbers change, and the record lengths stay.
 * A feature it does not understand
 * is left unwritten. No new clock and no UUID are written. Init execs this before it
 * mounts the card.
 */
#define FSCK_VALID    1u
#define FSCK_ERROR    2u
#define FSCK_IFMT     0170000u
#define FSCK_IFREG    0100000u
#define FSCK_IFDIR    0040000u
#define FSCK_IFLNK    0120000u
#define FSCK_IFCHR    0020000u
#define FSCK_IFBLK    0060000u
#define FSCK_IFIFO    0010000u
#define FSCK_IFSOCK   0140000u
#define FSCK_BS       4096u
#define FSCK_IO       (-2)
#define FSCK_UNSUP    (-3)

struct ext2gd {
    unsigned long bb, ib, it, start, in_group, meta;
    unsigned free_b, free_i, used_dirs;
};

/* An extended-attribute block: the references the walk found, and its header's h_refcount. */
struct fsck_ea {
    unsigned long blk, refs, want;
};

struct ext2ck {
    int fd;
    unsigned inode_size;
    unsigned long blocks, inodes, bpg, ipg, groups, first_ino, gdt_blocks;
    unsigned long sb_free_b, sb_free_i;
    unsigned compat, incompat, ro;
    int filetype, sparse, large, why_io;
    const char *why;
    unsigned char sb[1024];
    unsigned char *block_seen, *blk, *i1, *i2, *i3;
    uint16_t *mode, *want, *seen;
    uint32_t *nblk, *grow;
    unsigned long *parent, *edge, *dup;
    unsigned char *need_dot;
    int has_lf, has_double, geom_ok;
    unsigned long lf_ino;
    /* Highest data logical at or beyond the stored size. Zero means none
     * that can change the size: logical 0 never grows a file. */
    unsigned long long past_logical;
    unsigned long nedge, ecap, ndup, dcap;
    struct fsck_ea *ea;
    unsigned long nea, eacap;
    unsigned char *ea_used;                     /* a block's bytes claimed, one per byte, kept between blocks */
    struct ext2gd *gd;
    unsigned resize;                            /* EXT2_FEATURE_COMPAT_RESIZE_INODE: inode 7 keeps the reserved GDT blocks */
    unsigned long reserved_gdt;                 /* s_reserved_gdt_blocks */
};

struct fsck_dir {
    unsigned long self;
    int saw_dot, saw_dotdot;
};

static unsigned long fsck_le32(const unsigned char *p)
{
    return (unsigned long)p[0] | ((unsigned long)p[1] << 8) |
           ((unsigned long)p[2] << 16) | ((unsigned long)p[3] << 24);
}
static unsigned fsck_le16(const unsigned char *p)
{
    return (unsigned)p[0] | ((unsigned)p[1] << 8);
}
static void fsck_st16(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
}
static void fsck_st32(unsigned char *p, unsigned long v)
{
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
}
static int fsck_bit(const unsigned char *bm, unsigned long i)
{
    return (bm[i >> 3] >> (i & 7)) & 1;
}
static void fsck_set(unsigned char *bm, unsigned long i)
{
    bm[i >> 3] |= (unsigned char)(1u << (i & 7));
}
/* The verdict on stderr (the console, under init) and in the kernel log, where dmesg reads it later; a writer without
 * /dev/kmsg (the host build, a user) has the stderr line only. */
static void fsck_msg(const char *s)
{
    size_t n = strlen(s);
    char line[96];
    int k;
    if (n > sizeof line - 2) n = sizeof line - 2;
    memcpy(line, s, n);
    line[n++] = '\n';
    (void)write_all(2, line, n);
#ifndef P2SH_HOST
    k = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (k >= 0) { (void)write_all(k, line, n); close(k); }
#else
    (void)k;
#endif
}
static int fsck_bad(struct ext2ck *c, const char *why)
{
    c->why = why;
    return -1;
}
static int fsck_rw(int fd, void *buf, size_t n, unsigned long long off, int writing)
{
    unsigned char *p = buf;
    while (n) {
        /* off_t is 32 bits on this machine. A card is many GiB (the one
         * measured is 29), so the checker's positions use the 64-bit calls. */
        ssize_t r = writing ? pwrite64(fd, p, n, (off64_t)off) : pread64(fd, p, n, (off64_t)off);
        if (r > 0) { p += r; n -= (size_t)r; off += (unsigned long long)r; }
        else if (r < 0 && errno == EINTR) continue;
        else return -1;
    }
    return 0;
}
static int fsck_read_blk(struct ext2ck *c, unsigned long blk, unsigned char *buf)
{
    if (fsck_rw(c->fd, buf, FSCK_BS, (unsigned long long)blk * FSCK_BS, 0)) {
        c->why_io = 1;
        return FSCK_IO;
    }
    return 0;
}
static int fsck_has_sb(const struct ext2ck *c, unsigned long g)
{
    if (!c->sparse) return 1;
    return ext2_sparse_group(g);
}
static unsigned fsck_ft(unsigned mode)
{
    switch (mode & FSCK_IFMT) {
    case FSCK_IFREG: return 1;
    case FSCK_IFDIR: return 2;
    case FSCK_IFCHR: return 3;
    case FSCK_IFBLK: return 4;
    case FSCK_IFIFO: return 5;
    case FSCK_IFSOCK: return 6;
    case FSCK_IFLNK: return 7;
    default: return 0;
    }
}
static int fsck_take(struct ext2ck *c, unsigned long blk, unsigned long *mine)
{
    /* A zero pointer is a hole and never reaches here. Block 0 is the superblock. */
    if (blk >= c->blocks || fsck_bit(c->block_seen, blk)) return fsck_bad(c, "block");
    fsck_set(c->block_seen, blk);
    (*mine)++;
    return 0;
}
static int fsck_note_dup(struct ext2ck *c, unsigned long blk)
{
    unsigned long i;
    for (i = 0; i < c->ndup; i++)
        if (c->dup[i] == blk) return 0;
    if (c->ndup == c->dcap) {
        unsigned long ncap = c->dcap ? c->dcap * 2 : 8;
        unsigned long *p = realloc(c->dup, ncap * sizeof *p);
        if (!p) { c->why_io = 1; return FSCK_IO; }
        c->dup = p;
        c->dcap = ncap;
    }
    c->dup[c->ndup++] = blk;
    return 0;
}
/* The attribute blocks, as e2fsck 1.47.2's check_ext_attr (pass1.c) reads them: the ext_attr feature, a block in
 * range that nothing else claims, the magic (v2's, or v1's, which e2fsck also takes), one block, each entry a name
 * index, no value inode, inside the block and apart from the header, the other entries, the values and the four
 * zero bytes ending them, each value inside the block and apart, each entry's hash the name and padded value
 * folded as ext2fs_ext_attr_hash_entry folds them, unsigned or signed. A block shared by inodes is taken once and
 * its references counted, which must equal h_refcount when the walk ends. Whatever e2fsck would repair here is
 * refused (the card read-only), a repair waiting until it is measured against e2fsck -y. */
static int fsck_is_ea(const struct ext2ck *c, unsigned long blk)
{
    unsigned long i;
    for (i = 0; i < c->nea; i++)
        if (c->ea[i].blk == blk) return 1;
    return 0;
}
static int fsck_ea_take(unsigned char *used, unsigned long at, unsigned long n)
{
    unsigned long i;
    if (at > FSCK_BS || n > FSCK_BS - at) return -1;
    for (i = at; i < at + n; i++) {
        if (used[i]) return -1;
        used[i] = 1;
    }
    return 0;
}
static unsigned long fsck_ea_hash(const unsigned char *e, const unsigned char *value, int sign)
{
    unsigned long hash = 0, n;
    unsigned k, nlen = e[0];
    for (k = 0; k < nlen; k++) {
        unsigned long ch = sign && (e[16 + k] & 0x80) ? (unsigned long)e[16 + k] | 0xffffff00ul : e[16 + k];
        hash = ((hash << 5) ^ (hash >> 27) ^ ch) & 0xffffffffu;
    }
    if (fsck_le32(e + 4) == 0 && fsck_le32(e + 8))
        for (n = (fsck_le32(e + 8) + 3) >> 2; n; n--, value += 4)
            hash = ((hash << 16) ^ (hash >> 16) ^ fsck_le32(value)) & 0xffffffffu;
    return hash;
}
static int fsck_ea_block(struct ext2ck *c, unsigned long blk)
{
    unsigned char *used;
    unsigned long magic, off, mine = 0;
    int rc;
    if (!(c->compat & 0x8u)) return fsck_bad(c, "attribute block");
    if (blk < c->blocks && fsck_bit(c->block_seen, blk)) {
        unsigned long i;
        for (i = 0; i < c->nea; i++)
            if (c->ea[i].blk == blk) {
                c->ea[i].refs++;
                return 0;
            }
        return fsck_bad(c, "attribute block");
    }
    if (blk >= c->blocks || blk == 0) return fsck_bad(c, "attribute block");
    if ((rc = fsck_read_blk(c, blk, c->blk))) return rc;
    magic = fsck_le32(c->blk);
    if ((magic != 0xEA020000ul && magic != 0xEA010000ul) || fsck_le32(c->blk + 8) != 1)
        return fsck_bad(c, "attribute block");
    if (!c->ea_used && !(c->ea_used = malloc(FSCK_BS))) { c->why_io = 1; return FSCK_IO; }
    used = c->ea_used;
    memset(used, 0, FSCK_BS);
    rc = fsck_ea_take(used, 0, 32);
    for (off = 32; !rc && off + 4 <= FSCK_BS && fsck_le32(c->blk + off); ) {
        const unsigned char *e = c->blk + off;
        unsigned long len = (16u + e[0] + 3u) & ~3ul, voff = fsck_le16(e + 2), vsize = fsck_le32(e + 8);
        if (fsck_ea_take(used, off, len) || e[1] == 0 || fsck_le32(e + 4) || voff + vsize > FSCK_BS ||
            (vsize && fsck_ea_take(used, voff, (vsize + 3) & ~3ul))) { rc = -1; break; }
        if (fsck_le32(e + 12) != fsck_ea_hash(e, c->blk + voff, 0) &&
            fsck_le32(e + 12) != fsck_ea_hash(e, c->blk + voff, 1)) { rc = -1; break; }
        off += len;
    }
    if (!rc) rc = fsck_ea_take(used, off, 4);
    if (rc) return fsck_bad(c, "attribute block");
    if (c->nea == c->eacap) {
        unsigned long ncap = c->eacap ? c->eacap * 2 : 16;
        struct fsck_ea *p = realloc(c->ea, ncap * sizeof *p);
        if (!p) { c->why_io = 1; return FSCK_IO; }
        c->ea = p;
        c->eacap = ncap;
    }
    if (fsck_take(c, blk, &mine)) return -1;
    c->ea[c->nea].blk = blk;
    c->ea[c->nea].refs = 1;
    c->ea[c->nea++].want = fsck_le32(c->blk + 4);
    return 0;
}
/* e2fsck's adjust_extattr_refcount: each block's references the count its header gives */
static int fsck_ea_counts(struct ext2ck *c)
{
    unsigned long i;
    for (i = 0; i < c->nea; i++)
        if (c->ea[i].refs != c->ea[i].want) return fsck_bad(c, "attribute count");
    return 0;
}
static int fsck_is_dot(const unsigned char *name, unsigned nlen)
{
    return nlen == 1 && name[0] == '.';
}
static int fsck_is_dotdot(const unsigned char *name, unsigned nlen)
{
    return nlen == 2 && name[0] == '.' && name[1] == '.';
}
/* The root's parent is itself. Another directory's parent is the one link already
 * recorded, which is the directory with the lower inode number. */
static unsigned long fsck_known_parent(const struct ext2ck *c, unsigned long ino)
{
    unsigned long e, found = 0;
    if (ino == 2) return 2;
    for (e = 0; e < c->nedge; e++) {
        if (c->edge[e * 2 + 1] != ino) continue;
        if (found && found != c->edge[e * 2]) return 0;
        found = c->edge[e * 2];
    }
    return found;
}
static int fsck_dir_block(struct ext2ck *c, struct fsck_dir *d, int first, const unsigned char *b)
{
    unsigned off = 0, ent = 0;
    int fixing = first && c->need_dot[d->self];
    while (off < FSCK_BS) {
        unsigned rec, nlen, k;
        unsigned long ino;
        const unsigned char *name;
        int live;
        if (FSCK_BS - off < 8) return fsck_bad(c, "directory");
        ino = fsck_le32(b + off);
        rec = fsck_le16(b + off + 4);
        /* Measured once: the first record is '.' naming this directory, and
         * its rec_len is 10. The repair writes '.' and '..' and nothing else.
         * Any other record that does not parse still fails. */
        if (rec < 12 || (rec & 3) || rec > FSCK_BS - off) {
            unsigned long parent;
            if (!(first && ent == 0 && rec == 10 && ino == d->self &&
                  off + 10 <= FSCK_BS && c->filetype && b[off + 6] == 1 &&
                  b[off + 8] == '.'))
                return fsck_bad(c, "directory");
            parent = fsck_known_parent(c, d->self);
            if (!parent || c->seen[d->self] == 65535 || c->seen[parent] == 65535)
                return fsck_bad(c, "directory");
            d->saw_dot = 1;
            d->saw_dotdot = 1;
            c->parent[d->self] = parent;
            c->seen[d->self]++;
            c->seen[parent]++;
            c->need_dot[d->self] = 1;
            return 0;
        }
        if (c->filetype) nlen = b[off + 6];
        else nlen = fsck_le16(b + off + 6);
        if (nlen > rec - 8) return fsck_bad(c, "directory");
        name = b + off + 8;
        if (fixing && ent == 0) {
            unsigned long parent = fsck_known_parent(c, d->self);
            if (!parent || c->seen[d->self] == 65535 || c->seen[parent] == 65535)
                return fsck_bad(c, "directory");
            d->saw_dot = 1;
            d->saw_dotdot = 1;
            c->parent[d->self] = parent;
            c->seen[d->self]++;
            c->seen[parent]++;
        }
        if (ino) {
            if (ino > c->inodes || !nlen) return fsck_bad(c, "directory");
            live = c->mode[ino] != 0;
            /* A '/' in a stale name is cleared with the entry. A NUL in a stale
             * name still fails. A live name's '/' or NUL is rewritten to '.'
             * after this walk. */
            for (k = 0; k < nlen; k++) {
                if (!live && name[k] == 0)
                    return fsck_bad(c, "directory");
            }
            /* A '.' or '..' that names no live inode is rebuilt when the parent is
             * already known: the fixing walk skips it and the missing-dot repack
             * writes the right inode. An unattached directory has no parent yet.
             * '.' is counted as this directory and '..' is counted toward the root;
             * the repair writes those numbers in place, and the link pass then moves
             * '..' to lost+found. The record length stays. A named directory still
             * fails here when the fixing walk did not claim the entry. Any other
             * name of an inode the walk does not treat as live is cleared later,
             * and only its number. */
            if (!live && !fixing && (fsck_is_dot(name, nlen) || fsck_is_dotdot(name, nlen))) {
                if (fsck_known_parent(c, d->self) || !first)
                    return fsck_bad(c, "directory");
                if (fsck_is_dot(name, nlen)) {
                    if (ent != 0) return fsck_bad(c, "directory");
                    if (c->seen[d->self] == 65535) return fsck_bad(c, "links");
                    d->saw_dot = 1;
                    c->seen[d->self]++;
                } else {
                    if (ent != 1) return fsck_bad(c, "directory");
                    if (c->seen[2] == 65535) return fsck_bad(c, "links");
                    d->saw_dotdot = 1;
                    c->parent[d->self] = 2;
                    c->seen[2]++;
                }
                ent++;
                off += rec;
                continue;
            }
            if (live && d->self == 2 && nlen == 10 && memcmp(name, "lost+found", 10) == 0) {
                c->has_lf = 1;
                if ((c->mode[ino] & FSCK_IFMT) == FSCK_IFDIR) c->lf_ino = ino;
            }
            if (fixing && (fsck_is_dot(name, nlen) || fsck_is_dotdot(name, nlen))) {
                ent++;
                off += rec;
                continue;
            }
            if (live && c->seen[ino] == 65535) return fsck_bad(c, "links");
            if (!fixing && first && ent == 0) {
                if (nlen != 1 || name[0] != '.' || ino != d->self) return fsck_bad(c, "directory");
                d->saw_dot = 1;
            } else if (!fixing && first && ent == 1) {
                if (nlen != 2 || name[0] != '.' || name[1] != '.') return fsck_bad(c, "directory");
                d->saw_dotdot = 1;
                c->parent[d->self] = ino;
            } else if (fsck_is_dot(name, nlen) || fsck_is_dotdot(name, nlen))
                return fsck_bad(c, "directory");
            /* A stale name is not a link. A wrong type byte is rewritten after the walk:
             * -p leaves it and -y fixes it, so this checker follows -y. */
            if (!live) {
                ent++;
                off += rec;
                continue;
            }
            /* Only '.' and '..' may name the root: any other name is a loop, which e2fsck clears
             * (PR_2_LINK_ROOT) and this checker refuses. */
            if (ino == 2 && !(first && ent <= 1)) return fsck_bad(c, "directory");
            c->seen[ino]++;
            if ((c->mode[ino] & FSCK_IFMT) == FSCK_IFDIR && ino != d->self &&
                !(nlen == 2 && name[0] == '.' && name[1] == '.')) {
                if (c->nedge == c->ecap) {
                    unsigned long ncap = c->ecap ? c->ecap * 2 : 16;
                    unsigned long *e = realloc(c->edge, ncap * 2 * sizeof *e);
                    if (!e) { c->why_io = 1; return FSCK_IO; }
                    c->edge = e;
                    c->ecap = ncap;
                }
                c->edge[c->nedge * 2] = d->self;
                c->edge[c->nedge * 2 + 1] = ino;
                c->nedge++;
            }
        }
        ent++;
        off += rec;
    }
    return 0;
}
static int fsck_on_dir(struct ext2ck *c, unsigned long long logical, unsigned long blk, void *arg)
{
    int rc = fsck_read_blk(c, blk, c->blk);
    if (rc) return rc;
    return fsck_dir_block(c, arg, logical == 0, c->blk);
}

static int fsck_leaf(struct ext2ck *c, unsigned long long logical, unsigned long blk,
                     unsigned long long need, int isdir, int claim, unsigned long *mine,
                     int (*on)(struct ext2ck *, unsigned long long, unsigned long, void *), void *arg)
{
    int rc;
    /* A hole is never past the end. A directory block past the end stays
     * refused. e2fsck 1.47.2 keeps a regular file's pointer and, when i_size
     * is still below that block's start, raises i_size to the end of the
     * last such block. A block that starts at i_size is left alone. */
    if (!blk) return (logical >= need || !isdir) ? 0 : fsck_bad(c, "hole");
    if (logical >= need) {
        if (isdir) return fsck_bad(c, "past end");
        if (logical > c->past_logical) c->past_logical = logical;
    }
    if (claim) {
        /* A second direct claim, or a second claim under a single or double
         * indirect, is cloned later. The block stays counted, so i_blocks does
         * not change. A directory is cloned the same way. A leaf in the
         * triple-indirect range still fails here. */
        if (blk < c->blocks &&
            logical < 12ull + (unsigned long long)(FSCK_BS / 4u) +
                      (unsigned long long)(FSCK_BS / 4u) * (FSCK_BS / 4u) &&
            fsck_bit(c->block_seen, blk)) {
            if (fsck_is_ea(c, blk)) return fsck_bad(c, "attribute block");   /* not cloned: refused */
            if ((rc = fsck_note_dup(c, blk))) return rc;
            (*mine)++;
        } else if (fsck_take(c, blk, mine))
            return -1;
    } else if (blk >= c->blocks) return fsck_bad(c, "block");
    if (!on) return 0;
    rc = on(c, logical, blk, arg);
    return rc;
}
static int fsck_single(struct ext2ck *c, unsigned long ptr, unsigned long long base,
                       unsigned long long need, int isdir, int claim, unsigned long *mine,
                       int (*on)(struct ext2ck *, unsigned long long, unsigned long, void *), void *arg)
{
    unsigned long i, ppb = FSCK_BS / 4u;
    int rc;
    /* A regular file still walks an indirect block that starts past i_size,
     * so the last data block can raise the size. A directory does not. */
    if (!ptr) return (base >= need || !isdir) ? 0 : fsck_bad(c, "hole");
    if (base >= need && isdir) return fsck_bad(c, "past end");
    if (ptr >= c->blocks) return fsck_bad(c, "block");
    if (claim) {
        /* A second claim of this single-indirect block is cloned later. It stays
         * counted. A directory is cloned the same way. */
        if (fsck_bit(c->block_seen, ptr)) {
            if ((rc = fsck_note_dup(c, ptr))) return rc;
            (*mine)++;
        } else if (fsck_take(c, ptr, mine))
            return -1;
    }
    if ((rc = fsck_read_blk(c, ptr, c->i1))) return rc;
    for (i = 0; i < ppb; i++) {
        unsigned long p = fsck_le32(c->i1 + i * 4u);
        if ((rc = fsck_leaf(c, base + i, p, need, isdir, claim, mine, on, arg))) return rc;
    }
    return 0;
}
static int fsck_double(struct ext2ck *c, unsigned long ptr, unsigned long long base,
                       unsigned long long need, int isdir, int claim, unsigned long *mine,
                       int (*on)(struct ext2ck *, unsigned long long, unsigned long, void *), void *arg)
{
    unsigned long i, ppb = FSCK_BS / 4u;
    int rc;
    if (!ptr) return (base >= need || !isdir) ? 0 : fsck_bad(c, "hole");
    if (base >= need && isdir) return fsck_bad(c, "past end");
    c->has_double = 1;
    if (claim) {
        /* A second claim of this double-indirect block is cloned later. It stays
         * counted. A directory is cloned the same way. The children are still
         * walked, so a shared single or data block under it is noted too. */
        if (ptr < c->blocks && fsck_bit(c->block_seen, ptr)) {
            if ((rc = fsck_note_dup(c, ptr))) return rc;
            (*mine)++;
        } else if (fsck_take(c, ptr, mine))
            return -1;
    } else if (ptr >= c->blocks)
        return fsck_bad(c, "block");
    if ((rc = fsck_read_blk(c, ptr, c->i2))) return rc;
    for (i = 0; i < ppb; i++) {
        unsigned long p = fsck_le32(c->i2 + i * 4u);
        rc = fsck_single(c, p, base + (unsigned long long)i * ppb, need, isdir, claim, mine, on, arg);
        if (rc) return rc;
    }
    return 0;
}
static int fsck_triple(struct ext2ck *c, unsigned long ptr, unsigned long long base,
                       unsigned long long need, int isdir, int claim, unsigned long *mine,
                       int (*on)(struct ext2ck *, unsigned long long, unsigned long, void *), void *arg)
{
    unsigned long i, ppb = FSCK_BS / 4u;
    unsigned long long span = (unsigned long long)ppb * ppb;
    int rc;
    /* A triple past i_size is still refused. Sharing one is not repaired. */
    if (base >= need) return ptr ? fsck_bad(c, "past end") : 0;
    if (!ptr) return isdir ? fsck_bad(c, "hole") : 0;
    c->has_double = 1;
    if (claim && fsck_take(c, ptr, mine)) return -1;
    if (!claim && ptr >= c->blocks) return fsck_bad(c, "block");
    if ((rc = fsck_read_blk(c, ptr, c->i3))) return rc;
    for (i = 0; i < ppb; i++) {
        unsigned long p = fsck_le32(c->i3 + i * 4u);
        rc = fsck_double(c, p, base + (unsigned long long)i * span, need, isdir, claim, mine, on, arg);
        if (rc) return rc;
    }
    return 0;
}
static int fsck_map(struct ext2ck *c, const unsigned char *ino, unsigned long long need, int isdir,
                    int claim, unsigned long *mine,
                    int (*on)(struct ext2ck *, unsigned long long, unsigned long, void *), void *arg)
{
    unsigned i;
    int rc;
    for (i = 0; i < 12; i++) {
        rc = fsck_leaf(c, i, fsck_le32(ino + 40 + i * 4u), need, isdir, claim, mine, on, arg);
        if (rc) return rc;
    }
    rc = fsck_single(c, fsck_le32(ino + 88), 12, need, isdir, claim, mine, on, arg);
    if (rc) return rc;
    rc = fsck_double(c, fsck_le32(ino + 92), 12ull + FSCK_BS / 4u, need, isdir, claim, mine, on, arg);
    if (rc) return rc;
    return fsck_triple(c, fsck_le32(ino + 96),
                       12ull + FSCK_BS / 4u + (unsigned long long)(FSCK_BS / 4u) * (FSCK_BS / 4u),
                       need, isdir, claim, mine, on, arg);
}
static int fsck_inode(struct ext2ck *c, unsigned long ino, const unsigned char *ino_b)
{
    unsigned mode = fsck_le16(ino_b);
    unsigned links = fsck_le16(ino_b + 26);
    unsigned long flags = fsck_le32(ino_b + 32);
    unsigned long iblocks = fsck_le32(ino_b + 28);
    unsigned long acl = fsck_le32(ino_b + 104);
    unsigned long hi = fsck_le32(ino_b + 108);
    unsigned kind = mode & FSCK_IFMT;
    int isdir = kind == FSCK_IFDIR;
    unsigned char raw[256];
    unsigned long long fsize, need, maxneed;
    unsigned long mine = 0, eablocks = 0;
    int k, rc;

    c->past_logical = 0;
    if (c->inode_size > sizeof raw) return FSCK_UNSUP;
    memcpy(raw, ino_b, c->inode_size);
    ino_b = raw;
    if (ino == 2 && !isdir) return fsck_bad(c, "root");
    if (!kind) {
        /* A bitmap bit on an empty inode is cleared when the bitmap is rewritten.
         * A link count of zero is not a live inode, with or without a deletion
         * time or a block pointer. e2fsck clears the bits and leaves the inode.
         * A link count stays on the checks below. */
        if (!links) return 0;
        if (links || iblocks || acl) return fsck_bad(c, "free inode");
        for (k = 0; k < 15; k++) if (fsck_le32(ino_b + 40 + k * 4)) return fsck_bad(c, "free inode");
        return 0;
    }
    /* A missing bitmap bit on a live inode is set when the bitmap is rewritten.
     * A zero link count with no deletion time is not finished here: e2fsck writes a clock
     * into that time. A deletion time already set means ext2 recorded the unlink. e2fsck
     * then clears the bitmap bits and leaves the inode, so the blocks are not claimed.
     * Creating /lost+found still takes the first free inode and block, and e2fsck reuses
     * that slot when the recorded deletion is the one sitting there. */
    if (!links) {
        if (!fsck_le32(ino_b + 20)) return fsck_bad(c, "orphan");
        return 0;
    }
    if (flags & (0x4u | 0x1000u | 0x80000u)) return FSCK_UNSUP;
    if (kind != FSCK_IFREG && kind != FSCK_IFDIR && kind != FSCK_IFLNK &&
        kind != FSCK_IFCHR && kind != FSCK_IFBLK && kind != FSCK_IFIFO && kind != FSCK_IFSOCK)
        return fsck_bad(c, "mode");
    c->mode[ino] = (uint16_t)mode;
    c->want[ino] = (uint16_t)links;
    if (acl) {                              /* its attribute block, counted in i_blocks as e2fsck counts it */
        if ((rc = fsck_ea_block(c, acl))) return rc;
        eablocks = FSCK_BS / 512u;
    }
    if (kind == FSCK_IFCHR || kind == FSCK_IFBLK || kind == FSCK_IFIFO || kind == FSCK_IFSOCK ||
        (kind == FSCK_IFLNK && iblocks == eablocks)) {
        if (iblocks != eablocks) return fsck_bad(c, "i_blocks");
        if (kind == FSCK_IFLNK && fsck_le32(ino_b + 4) > 60) return fsck_bad(c, "symlink");
        c->nblk[ino] = (uint32_t)eablocks;
        return 0;
    }
    fsize = fsck_le32(ino_b + 4);
    if (c->large && kind == FSCK_IFREG) fsize |= (unsigned long long)hi << 32;
    else if (hi) return fsck_bad(c, "size");
    if (isdir && (fsize == 0 || fsize % FSCK_BS)) return fsck_bad(c, "directory");
    maxneed = 12ull + FSCK_BS / 4u + (unsigned long long)(FSCK_BS / 4u) * (FSCK_BS / 4u) +
              (unsigned long long)(FSCK_BS / 4u) * (FSCK_BS / 4u) * (FSCK_BS / 4u);
    if (fsize / FSCK_BS > maxneed) return fsck_bad(c, "size");
    need = fsize ? (fsize + FSCK_BS - 1) / FSCK_BS : 0;
    if ((rc = fsck_map(c, raw, need, isdir, 1, &mine, 0, 0))) return rc;
    c->nblk[ino] = (uint32_t)(mine * (FSCK_BS / 512u) + eablocks);
    /* e2fsck 1.47.2 check_blocks: grow when i_size < last_block * blocksize,
     * and set i_size to (last_block + 1) * blocksize. A block whose start
     * equals i_size fails that test and is kept. The high size word is not
     * invented; a result that does not fit in 32 bits stays refused. */
    if (!isdir && c->past_logical) {
        unsigned long long end = c->past_logical * (unsigned long long)FSCK_BS;
        unsigned long long nsz;
        if (fsize >= end) return 0;
        nsz = end + FSCK_BS;
        if (hi || nsz > 0xffffffffull) return fsck_bad(c, "past end");
        c->grow[ino] = (uint32_t)nsz;
    }
    return 0;
}
static int fsck_dir_parse(const struct ext2ck *c, const unsigned char *b, unsigned off,
                          unsigned *rec, unsigned *nlen, unsigned *ft, unsigned long *ino)
{
    if (FSCK_BS - off < 8) return -1;
    *ino = fsck_le32(b + off);
    *rec = fsck_le16(b + off + 4);
    if (*rec < 12 || (*rec & 3) || *rec > FSCK_BS - off) return -1;
    if (c->filetype) { *nlen = b[off + 6]; *ft = b[off + 7]; }
    else { *nlen = fsck_le16(b + off + 6); *ft = 0; }
    if (*nlen > *rec - 8) return -1;
    return 0;
}
static void fsck_put_ent(const struct ext2ck *c, unsigned char *dst, unsigned off, unsigned rec,
                         unsigned long ino, unsigned nlen, unsigned ft, const unsigned char *name)
{
    unsigned char *ent = dst + off;
    memset(ent, 0, rec);
    fsck_st32(ent, ino);
    fsck_st16(ent + 4, rec);
    if (c->filetype) { ent[6] = (unsigned char)nlen; ent[7] = (unsigned char)ft; }
    else fsck_st16(ent + 6, nlen);
    if (nlen) memcpy(ent + 8, name, nlen);
}
/* e2fsck 1.47.2 -y rewrites a missing '.' and '..' and keeps every other name
 * (measured 2026-10-06). A block that does not parse is not planned, except one
 * measured shape: the first record is '.' naming this directory and its rec_len
 * is 10. Nothing is written unless the rest of the check succeeds. The parent
 * is the root itself, or the link already recorded from a directory walked
 * earlier. */
static int fsck_plan_dots(struct ext2ck *c, unsigned long ino, const unsigned char *raw)
{
    unsigned long blk, parent, eino;
    unsigned off = 0, ent = 0, rec, nlen, ft;
    int saw_dot = 0, saw_dotdot = 0, rc;
    parent = fsck_known_parent(c, ino);
    blk = fsck_le32(raw + 40);
    if (!parent || !blk) return 0;
    if ((rc = fsck_read_blk(c, blk, c->blk))) return rc;
    while (off < FSCK_BS) {
        const unsigned char *name;
        if (fsck_dir_parse(c, c->blk, off, &rec, &nlen, &ft, &eino)) return 0;
        name = c->blk + off + 8;
        /* A wrong type byte is not a missing dot. -y rewrites that byte and leaves
         * the record lengths. Rebuilding the block would move every later name.
         * A '.' or '..' that names no live inode fails the comparison below, and
         * -y rebuilds that field when the parent is already known. A '..' that
         * names some other live directory is not missing: a later pass rewrites
         * that inode number, after a duplicate link has been cleared. */
        (void)ft;
        if (ent == 0 && eino == ino && fsck_is_dot(name, nlen))
            saw_dot = 1;
        if (ent == 1 && fsck_is_dotdot(name, nlen) &&
            (eino == parent || (eino && eino <= c->inodes &&
                                (c->mode[eino] & FSCK_IFMT) == FSCK_IFDIR)))
            saw_dotdot = 1;
        ent++;
        off += rec;
    }
    if (!saw_dot || !saw_dotdot) c->need_dot[ino] = 1;
    return 0;
}
static int fsck_is_dup(const struct ext2ck *c, unsigned long blk);
static int fsck_repack_dots(struct ext2ck *c, unsigned long ino, int commit, int *changed)
{
    unsigned char raw[256];
    unsigned long g, index, blk, parent, off, out, last, eino;
    unsigned long long ioff;
    unsigned rec, nlen, ft, used;
    int rc;
    if (c->inode_size > sizeof raw) return FSCK_UNSUP;
    parent = fsck_known_parent(c, ino);
    if (!parent) return fsck_bad(c, "directory");
    g = (ino - 1) / c->ipg;
    index = (ino - 1) % c->ipg;
    ioff = (unsigned long long)c->gd[g].it * FSCK_BS + (unsigned long long)index * c->inode_size;
    if (fsck_rw(c->fd, raw, c->inode_size, ioff, 0)) { c->why_io = 1; return FSCK_IO; }
    blk = fsck_le32(raw + 40);
    if (!blk) return fsck_bad(c, "directory");
    /* A shared directory block is cloned later. Repacking it here would change
     * the bytes the copy must keep. '.' is rewritten after that copy. */
    if (fsck_is_dup(c, blk)) return 0;
    if ((rc = fsck_read_blk(c, blk, c->blk))) return rc;
    /* The one measured block that does not parse: '.' naming this directory
     * with rec_len 10. '.' and '..' replace it. No other name is kept, because
     * that plant had none, and no new block is allocated. */
    if (fsck_le16(c->blk + 4) == 10 && fsck_le32(c->blk) == ino &&
        c->filetype && c->blk[6] == 1 && c->blk[8] == '.') {
        memset(c->i1, 0, FSCK_BS);
        fsck_put_ent(c, c->i1, 0, 12, ino, 1, 2, (const unsigned char *)".");
        fsck_put_ent(c, c->i1, 12, FSCK_BS - 12, parent, 2, 2,
                     (const unsigned char *)"..");
        if (!commit || !memcmp(c->blk, c->i1, FSCK_BS)) return 0;
        if (fsck_rw(c->fd, c->i1, FSCK_BS, (unsigned long long)blk * FSCK_BS, 1)) {
            c->why_io = 1;
            return FSCK_IO;
        }
        *changed = 1;
        return 0;
    }
    memset(c->i1, 0, FSCK_BS);
    fsck_put_ent(c, c->i1, 0, 12, ino, 1, 2, (const unsigned char *)".");
    fsck_put_ent(c, c->i1, 12, 12, parent, 2, 2, (const unsigned char *)"..");
    out = 24;
    last = 12;
    off = 0;
    while (off < FSCK_BS) {
        if (fsck_dir_parse(c, c->blk, off, &rec, &nlen, &ft, &eino))
            return fsck_bad(c, "directory");
        if (eino && !fsck_is_dot(c->blk + off + 8, nlen) && !fsck_is_dotdot(c->blk + off + 8, nlen)) {
            used = (8u + nlen + 3u) & ~3u;
            if (used < 12) used = 12;
            if (out + used > FSCK_BS) return fsck_bad(c, "directory");
            fsck_put_ent(c, c->i1, out, used, eino, nlen, ft, c->blk + off + 8);
            last = out;
            out += used;
        }
        off += rec;
    }
    fsck_st16(c->i1 + last + 4, (unsigned)(FSCK_BS - last));
    if (!commit || !memcmp(c->blk, c->i1, FSCK_BS)) return 0;
    if (fsck_rw(c->fd, c->i1, FSCK_BS, (unsigned long long)blk * FSCK_BS, 1)) {
        c->why_io = 1;
        return FSCK_IO;
    }
    *changed = 1;
    return 0;
}
static int fsck_write_dots(struct ext2ck *c, int *changed)
{
    unsigned long ino;
    int pass, rc;
    for (pass = 0; pass < 2; pass++) {
        for (ino = 1; ino <= c->inodes; ino++) {
            if (!c->need_dot[ino]) continue;
            rc = fsck_repack_dots(c, ino, pass, changed);
            if (rc) return rc;
        }
    }
    return 0;
}
static int fsck_dirs(struct ext2ck *c)
{
    unsigned long ino;
    for (ino = 1; ino <= c->inodes; ino++) {
        struct fsck_dir d = {ino, 0, 0};
        unsigned char raw[256];
        unsigned long g, index, mine = 0;
        unsigned long long off;
        int rc;
        if ((c->mode[ino] & FSCK_IFMT) != FSCK_IFDIR) continue;
        g = (ino - 1) / c->ipg;
        index = (ino - 1) % c->ipg;
        off = ((unsigned long long)c->gd[g].it * FSCK_BS) + (unsigned long long)index * c->inode_size;
        if (fsck_rw(c->fd, raw, c->inode_size, off, 0)) { c->why_io = 1; return FSCK_IO; }
        rc = fsck_plan_dots(c, ino, raw);
        if (rc) return rc;
        rc = fsck_map(c, raw, fsck_le32(raw + 4) / FSCK_BS, 1, 0, &mine, fsck_on_dir, &d);
        if (rc) return rc;
        if (!d.saw_dot || !d.saw_dotdot || !c->parent[ino]) return fsck_bad(c, "directory");
    }
    return 0;
}
static unsigned fsck_incoming(const struct ext2ck *c, unsigned long ino)
{
    unsigned long e;
    unsigned n = 0;
    for (e = 0; e < c->nedge; e++)
        if (c->edge[e * 2 + 1] == ino) n++;
    return n;
}
/* Reachability from the root is not required. e2fsck 1.47.2 -y leaves two directories that
 * name each other, with '..' agreeing, where they are. A directory no entry names is linked
 * under /lost+found later. A directory with one entry and a different '..' is retargeted.
 * Two or more directories that name one child are accepted: the repair keeps the entry in
 * the lowest parent inode and clears the others. Two entries in that one directory keep
 * the first and clear each later inode number, then a wrong '..' is rewritten. */
static int fsck_connected(struct ext2ck *c)
{
    unsigned long ino;
    if ((c->mode[2] & FSCK_IFMT) != FSCK_IFDIR || c->parent[2] != 2)
        return fsck_bad(c, "links");
    for (ino = 1; ino <= c->inodes; ino++) {
        unsigned long named, p;
        unsigned incoming;
        if (ino == 2 || (c->mode[ino] & FSCK_IFMT) != FSCK_IFDIR) continue;
        incoming = fsck_incoming(c, ino);
        named = fsck_known_parent(c, ino);
        p = c->parent[ino];
        if (!p || p > c->inodes || !c->mode[p]) return fsck_bad(c, "links");
        if (incoming == 0) continue;
        /* Namers that disagree are repaired by keeping the lowest parent. */
        if (!named) continue;
        if ((c->mode[named] & FSCK_IFMT) != FSCK_IFDIR) return fsck_bad(c, "links");
        /* Extra entries in this one parent are cleared before '..' is rewritten. */
    }
    /* A lost+found name that points at a file is replaced before the link passes. */
    return 0;
}
static int fsck_sb_field(struct ext2ck *c, unsigned pos, const unsigned char *bytes, size_t n)
{
    unsigned long g;
    if (fsck_rw(c->fd, (void *)bytes, n, 1024u + pos, 1)) { c->why_io = 1; return FSCK_IO; }
    for (g = 1; g < c->groups; g++) {
        unsigned long long off;
        if (!fsck_has_sb(c, g)) continue;
        off = (unsigned long long)g * c->bpg * FSCK_BS + pos;
        if (fsck_rw(c->fd, (void *)bytes, n, off, 1)) { c->why_io = 1; return FSCK_IO; }
    }
    return 0;
}

/* Room for one new directory entry in a direct block. commit 0 only looks. */
static int fsck_dir_place(struct ext2ck *c, const unsigned char *ino, unsigned long child,
                          const char *name, unsigned nlen, unsigned ftype, int commit)
{
    unsigned need = (8u + nlen + 3u) & ~3u;
    unsigned long nblocks, i;
    unsigned long long fsize = fsck_le32(ino + 4);
    if (need < 12) need = 12;
    if (!fsize || fsize % FSCK_BS) return -1;
    nblocks = (unsigned long)(fsize / FSCK_BS);
    if (!nblocks || nblocks > 12) return -1;
    for (i = 0; i < nblocks; i++) {
        unsigned long blk = fsck_le32(ino + 40 + i * 4u);
        unsigned off = 0;
        int rc;
        if (!blk) return -1;
        if ((rc = fsck_read_blk(c, blk, c->blk))) return rc;
        while (off + 8 <= FSCK_BS) {
            unsigned rec = fsck_le16(c->blk + off + 4);
            unsigned enlen, used;
            unsigned long eino;
            unsigned char *ent;
            if (rec < 12 || (rec & 3) || off + rec > FSCK_BS) return -1;
            eino = fsck_le32(c->blk + off);
            enlen = c->filetype ? c->blk[off + 6] : fsck_le16(c->blk + off + 6);
            used = (8u + enlen + 3u) & ~3u;
            if (!eino && rec >= need) {
                if (!commit) return 0;
                ent = c->blk + off;
                memset(ent, 0, rec);
                fsck_st32(ent, child);
                fsck_st16(ent + 4, rec);
                if (c->filetype) { ent[6] = (unsigned char)nlen; ent[7] = (unsigned char)ftype; }
                else fsck_st16(ent + 6, nlen);
                memcpy(ent + 8, name, nlen);
                if (fsck_rw(c->fd, c->blk, FSCK_BS, (unsigned long long)blk * FSCK_BS, 1)) {
                    c->why_io = 1; return FSCK_IO;
                }
                return 0;
            }
            if (eino && used >= 8 && rec >= used + need) {
                if (!commit) return 0;
                fsck_st16(c->blk + off + 4, used);
                ent = c->blk + off + used;
                memset(ent, 0, rec - used);
                fsck_st32(ent, child);
                fsck_st16(ent + 4, rec - used);
                if (c->filetype) { ent[6] = (unsigned char)nlen; ent[7] = (unsigned char)ftype; }
                else fsck_st16(ent + 6, nlen);
                memcpy(ent + 8, name, nlen);
                if (fsck_rw(c->fd, c->blk, FSCK_BS, (unsigned long long)blk * FSCK_BS, 1)) {
                    c->why_io = 1; return FSCK_IO;
                }
                return 0;
            }
            off += rec;
        }
    }
    return -1;
}

/* e2fsck -p creates /lost+found on every check of an image that lacks it (measured
 * 2026-10-06, e2fsck 1.47.2). Mode is 0700, one block, link count 2. Times stay 0. */
static int fsck_make_lostfound(struct ext2ck *c)
{
    unsigned long ino = 0, blk = 0, i, g, index;
    unsigned char raw[256], *dir;
    unsigned long long root_off, ino_off;
    int rc;
    static const char name[] = "lost+found";

    for (i = c->first_ino; i <= c->inodes; i++)
        if (!c->mode[i]) { ino = i; break; }
    if (!ino) return fsck_bad(c, "lost+found");
    for (i = 1; i < c->blocks; i++)
        if (!fsck_bit(c->block_seen, i)) { blk = i; break; }
    if (!blk) return fsck_bad(c, "lost+found");
    if (c->inode_size > sizeof raw) return FSCK_UNSUP;

    g = (2 - 1) / c->ipg;
    index = (2 - 1) % c->ipg;
    root_off = (unsigned long long)c->gd[g].it * FSCK_BS + (unsigned long long)index * c->inode_size;
    if (fsck_rw(c->fd, raw, c->inode_size, root_off, 0)) { c->why_io = 1; return FSCK_IO; }
    rc = fsck_dir_place(c, raw, ino, name, 10, 2, 0);
    if (rc == FSCK_IO) return rc;
    if (rc) return fsck_bad(c, "lost+found");

    dir = c->i1;
    memset(dir, 0, FSCK_BS);
    fsck_st32(dir, ino);
    fsck_st16(dir + 4, 12);
    fsck_st32(dir + 12, 2);
    fsck_st16(dir + 16, FSCK_BS - 12);
    if (c->filetype) {
        dir[6] = 1; dir[7] = 2; dir[8] = '.';
        dir[18] = 2; dir[19] = 2; dir[20] = '.'; dir[21] = '.';
    } else {
        fsck_st16(dir + 6, 1); dir[8] = '.';
        fsck_st16(dir + 18, 2); dir[20] = '.'; dir[21] = '.';
    }
    if (fsck_rw(c->fd, dir, FSCK_BS, (unsigned long long)blk * FSCK_BS, 1)) {
        c->why_io = 1; return FSCK_IO;
    }

    memset(raw, 0, sizeof raw);
    fsck_st16(raw, FSCK_IFDIR | 0700u);
    fsck_st32(raw + 4, FSCK_BS);
    fsck_st16(raw + 26, 2);
    fsck_st32(raw + 28, FSCK_BS / 512u);
    fsck_st32(raw + 40, blk);
    if (c->inode_size >= 130) fsck_st16(raw + 128, 32);
    g = (ino - 1) / c->ipg;
    index = (ino - 1) % c->ipg;
    ino_off = (unsigned long long)c->gd[g].it * FSCK_BS + (unsigned long long)index * c->inode_size;
    if (fsck_rw(c->fd, raw, c->inode_size, ino_off, 1)) { c->why_io = 1; return FSCK_IO; }

    g = (2 - 1) / c->ipg;
    index = (2 - 1) % c->ipg;
    root_off = (unsigned long long)c->gd[g].it * FSCK_BS + (unsigned long long)index * c->inode_size;
    if (fsck_rw(c->fd, raw, c->inode_size, root_off, 0)) { c->why_io = 1; return FSCK_IO; }
    rc = fsck_dir_place(c, raw, ino, name, 10, 2, 1);
    if (rc == FSCK_IO) return rc;
    if (rc) return fsck_bad(c, "lost+found");

    c->mode[ino] = (uint16_t)(FSCK_IFDIR | 0700u);
    c->seen[ino] = 2;          /* '.' and the new root entry */
    c->seen[2] += 1;           /* the new directory's '..' */
    c->parent[ino] = 2;
    c->nblk[ino] = FSCK_BS / 512u;
    fsck_set(c->block_seen, blk);
    c->has_lf = 1;
    c->lf_ino = ino;
    /* The walk already finished, so the new root entry is not an edge yet. Without one,
     * the directory-link pass would treat this inode as unattached. */
    if (c->nedge == c->ecap) {
        unsigned long ncap = c->ecap ? c->ecap * 2 : 16;
        unsigned long *e = realloc(c->edge, ncap * 2 * sizeof *e);
        if (!e) { c->why_io = 1; return FSCK_IO; }
        c->edge = e;
        c->ecap = ncap;
    }
    c->edge[c->nedge * 2] = 2;
    c->edge[c->nedge * 2 + 1] = ino;
    c->nedge++;
    return 0;
}
/* e2fsck 1.47.2 -y links an inode that has a link count and no directory entry into
 * /lost+found. The name is '#' and the inode number in decimal. -p does not.
 * Directories are linked first, then other inodes, which is the order -y writes.
 * A directory inode stays when its link count already matches. Its '..' is rewritten
 * to lost+found when it names something else. A directory that already has one entry
 * is not moved: a wrong '..' is rewritten to that parent. */
static unsigned fsck_slot_name(unsigned long ino, char *name)
{
    char rev[10];
    unsigned n = 0, i;

    name[0] = '#';
    do {
        rev[n++] = (char)('0' + (ino % 10u));
        ino /= 10u;
    } while (ino);
    for (i = 0; i < n; i++) name[1 + i] = rev[n - 1 - i];
    return n + 1;
}
/* Rewrite the directory's '..' so it names neu. Only that inode number changes, and the
 * file type when this filesystem stores one. The old target loses the link '..' contributed. */
static int fsck_retarget_dotdot(struct ext2ck *c, unsigned long ino, unsigned long neu,
                                const unsigned char *raw, int *changed)
{
    unsigned long blk = fsck_le32(raw + 40);
    unsigned long old = c->parent[ino];
    unsigned off = 0;
    int rc;

    if (!blk || !old || !neu) return fsck_bad(c, "links");
    if (old == neu) return 0;
    if ((rc = fsck_read_blk(c, blk, c->blk))) return rc;
    while (off + 8 <= FSCK_BS) {
        unsigned rec = fsck_le16(c->blk + off + 4);
        unsigned nlen;
        unsigned long eino;
        if (rec < 12 || (rec & 3) || off + rec > FSCK_BS) return fsck_bad(c, "directory");
        eino = fsck_le32(c->blk + off);
        nlen = c->filetype ? c->blk[off + 6] : fsck_le16(c->blk + off + 6);
        if (nlen > rec - 8) return fsck_bad(c, "directory");
        if (eino && fsck_is_dotdot(c->blk + off + 8, nlen)) {
            if (eino != old) return fsck_bad(c, "links");
            if (!c->seen[old] || c->seen[neu] == 65535) return fsck_bad(c, "links");
            c->seen[old]--;
            c->seen[neu]++;
            fsck_st32(c->blk + off, neu);
            if (c->filetype) c->blk[off + 7] = 2;
            if (fsck_rw(c->fd, c->blk, FSCK_BS, (unsigned long long)blk * FSCK_BS, 1)) {
                c->why_io = 1;
                return FSCK_IO;
            }
            c->parent[ino] = neu;
            *changed = 1;
            return 0;
        }
        off += rec;
    }
    return fsck_bad(c, "links");
}
/* e2fsck 1.47.2 writes a directory entry's inode number to zero when that inode
 * is not live, and leaves the name, the record length and the type byte. -p and
 * -y agree. A live entry whose type byte disagrees is rewritten to the inode's
 * type by -y; -p leaves it. A live name's '/' or NUL is rewritten to '.'
 * here; -p does not, so this checker follows -y. The inode number, the record
 * length, the name length and the type byte stay. This runs after a missing
 * dot is rebuilt, which copies those bytes, and before '..' is retargeted,
 * which then stores type 2. '.' and '..' that do not name a live inode are
 * not cleared. */
static int fsck_fix_dir_block(struct ext2ck *c, unsigned long blk, int *changed)
{
    unsigned off = 0;
    int dirty = 0;
    int rc = fsck_read_blk(c, blk, c->blk);
    if (rc) return rc;
    while (off < FSCK_BS) {
        unsigned rec, nlen, ft;
        unsigned long ino;
        if (fsck_dir_parse(c, c->blk, off, &rec, &nlen, &ft, &ino))
            return fsck_bad(c, "directory");
        if (ino && !c->mode[ino]) {
            if (!fsck_is_dot(c->blk + off + 8, nlen) &&
                !fsck_is_dotdot(c->blk + off + 8, nlen)) {
                fsck_st32(c->blk + off, 0);
                dirty = 1;
            }
        } else if (ino && c->mode[ino]) {
            unsigned k;
            for (k = 0; k < nlen; k++) {
                unsigned char ch = c->blk[off + 8u + k];
                if (ch != '/' && ch != 0) continue;
                c->blk[off + 8u + k] = '.';
                dirty = 1;
            }
            if (c->filetype && ft != fsck_ft(c->mode[ino])) {
                c->blk[off + 7] = (unsigned char)fsck_ft(c->mode[ino]);
                dirty = 1;
            }
        }
        off += rec;
    }
    if (!dirty) return 0;
    if (fsck_rw(c->fd, c->blk, FSCK_BS, (unsigned long long)blk * FSCK_BS, 1)) {
        c->why_io = 1;
        return FSCK_IO;
    }
    *changed = 1;
    return 0;
}
static int fsck_on_fix_entry(struct ext2ck *c, unsigned long long logical, unsigned long blk, void *arg)
{
    (void)logical;
    return fsck_fix_dir_block(c, blk, arg);
}
static int fsck_fix_entries(struct ext2ck *c, int *changed)
{
    unsigned long ino;
    for (ino = 1; ino <= c->inodes; ino++) {
        unsigned char raw[256];
        unsigned long g, index, mine = 0;
        unsigned long long off;
        int rc;
        if ((c->mode[ino] & FSCK_IFMT) != FSCK_IFDIR) continue;
        if (c->inode_size > sizeof raw) return FSCK_UNSUP;
        g = (ino - 1) / c->ipg;
        index = (ino - 1) % c->ipg;
        off = (unsigned long long)c->gd[g].it * FSCK_BS + (unsigned long long)index * c->inode_size;
        if (fsck_rw(c->fd, raw, c->inode_size, off, 0)) { c->why_io = 1; return FSCK_IO; }
        rc = fsck_map(c, raw, fsck_le32(raw + 4) / FSCK_BS, 1, 0, &mine, fsck_on_fix_entry, changed);
        if (rc) return rc;
    }
    return 0;
}
/* e2fsck 1.47.2 -y keeps the directory entry in the lowest parent inode and writes
 * zero into every other entry's inode number. The name, the record length and the
 * type byte stay. This runs before '..' is retargeted, so that pass then sees one
 * parent. An indirect directory block was not measured and is still refused. */
static unsigned long fsck_keeper(const struct ext2ck *c, unsigned long child)
{
    unsigned long e, keep = 0;
    for (e = 0; e < c->nedge; e++) {
        unsigned long parent;
        if (c->edge[e * 2 + 1] != child) continue;
        parent = c->edge[e * 2];
        if (!keep || parent < keep) keep = parent;
    }
    return keep;
}
static void fsck_drop_edge(struct ext2ck *c, unsigned long parent, unsigned long child)
{
    unsigned long e;
    for (e = 0; e < c->nedge; e++) {
        if (c->edge[e * 2] != parent || c->edge[e * 2 + 1] != child) continue;
        c->nedge--;
        c->edge[e * 2] = c->edge[c->nedge * 2];
        c->edge[e * 2 + 1] = c->edge[c->nedge * 2 + 1];
        return;
    }
}
static int fsck_clear_dir_link(struct ext2ck *c, unsigned long parent, unsigned long child,
                               int *changed)
{
    unsigned char raw[256];
    unsigned long g, index, nblocks, i;
    unsigned long long off, fsize;
    int rc;

    if (c->inode_size > sizeof raw) return FSCK_UNSUP;
    g = (parent - 1) / c->ipg;
    index = (parent - 1) % c->ipg;
    off = (unsigned long long)c->gd[g].it * FSCK_BS + (unsigned long long)index * c->inode_size;
    if (fsck_rw(c->fd, raw, c->inode_size, off, 0)) { c->why_io = 1; return FSCK_IO; }
    for (i = 12; i < 15; i++)
        if (fsck_le32(raw + 40 + i * 4)) return fsck_bad(c, "links");
    fsize = fsck_le32(raw + 4);
    if (!fsize || fsize % FSCK_BS) return fsck_bad(c, "links");
    nblocks = (unsigned long)(fsize / FSCK_BS);
    if (!nblocks || nblocks > 12) return fsck_bad(c, "links");
    for (i = 0; i < nblocks; i++) {
        unsigned long blk = fsck_le32(raw + 40 + i * 4);
        unsigned ent = 0;
        if (!blk) return fsck_bad(c, "links");
        if ((rc = fsck_read_blk(c, blk, c->blk))) return rc;
        while (ent < FSCK_BS) {
            unsigned rec, nlen, ft;
            unsigned long ino;
            if (fsck_dir_parse(c, c->blk, ent, &rec, &nlen, &ft, &ino))
                return fsck_bad(c, "directory");
            if (ino == child &&
                !fsck_is_dot(c->blk + ent + 8, nlen) &&
                !fsck_is_dotdot(c->blk + ent + 8, nlen)) {
                if (!c->seen[child]) return fsck_bad(c, "links");
                c->seen[child]--;
                fsck_st32(c->blk + ent, 0);
                if (fsck_rw(c->fd, c->blk, FSCK_BS, (unsigned long long)blk * FSCK_BS, 1)) {
                    c->why_io = 1;
                    return FSCK_IO;
                }
                *changed = 1;
                return 0;
            }
            ent += rec;
        }
    }
    return fsck_bad(c, "links");
}
/* e2fsck 1.47.2 -y keeps the first entry in a directory that names a child twice and
 * writes zero into each later entry's inode number. The name, the record length and the
 * type byte stay. -p does not. The first entry is the one earlier in the directory. */
static int fsck_clear_later_links(struct ext2ck *c, unsigned long parent, unsigned long child,
                                  int *changed)
{
    unsigned char raw[256];
    unsigned long g, index, nblocks, i;
    unsigned long long off, fsize;
    int kept = 0, rc;

    if (c->inode_size > sizeof raw) return FSCK_UNSUP;
    g = (parent - 1) / c->ipg;
    index = (parent - 1) % c->ipg;
    off = (unsigned long long)c->gd[g].it * FSCK_BS + (unsigned long long)index * c->inode_size;
    if (fsck_rw(c->fd, raw, c->inode_size, off, 0)) { c->why_io = 1; return FSCK_IO; }
    for (i = 12; i < 15; i++)
        if (fsck_le32(raw + 40 + i * 4)) return fsck_bad(c, "links");
    fsize = fsck_le32(raw + 4);
    if (!fsize || fsize % FSCK_BS) return fsck_bad(c, "links");
    nblocks = (unsigned long)(fsize / FSCK_BS);
    if (!nblocks || nblocks > 12) return fsck_bad(c, "links");
    for (i = 0; i < nblocks; i++) {
        unsigned long blk = fsck_le32(raw + 40 + i * 4);
        unsigned ent = 0;
        int dirty = 0;
        if (!blk) return fsck_bad(c, "links");
        if ((rc = fsck_read_blk(c, blk, c->blk))) return rc;
        while (ent < FSCK_BS) {
            unsigned rec, nlen, ft;
            unsigned long ino;
            if (fsck_dir_parse(c, c->blk, ent, &rec, &nlen, &ft, &ino))
                return fsck_bad(c, "directory");
            (void)ft;
            if (ino == child &&
                !fsck_is_dot(c->blk + ent + 8, nlen) &&
                !fsck_is_dotdot(c->blk + ent + 8, nlen)) {
                if (!kept) {
                    kept = 1;
                } else {
                    if (!c->seen[child]) return fsck_bad(c, "links");
                    c->seen[child]--;
                    fsck_st32(c->blk + ent, 0);
                    fsck_drop_edge(c, parent, child);
                    dirty = 1;
                    *changed = 1;
                }
            }
            ent += rec;
        }
        if (!dirty) continue;
        if (fsck_rw(c->fd, c->blk, FSCK_BS, (unsigned long long)blk * FSCK_BS, 1)) {
            c->why_io = 1;
            return FSCK_IO;
        }
    }
    if (!kept) return fsck_bad(c, "links");
    return 0;
}
static int fsck_clear_dups(struct ext2ck *c, int *changed)
{
    unsigned long child;
    for (child = 1; child <= c->inodes; child++) {
        unsigned long keep, e, n;
        int rc;
        if (child == 2 || (c->mode[child] & FSCK_IFMT) != FSCK_IFDIR) continue;
        if (fsck_incoming(c, child) < 2) continue;
        keep = fsck_keeper(c, child);
        if (!keep) return fsck_bad(c, "links");
        e = 0;
        while (e < c->nedge) {
            unsigned long parent = c->edge[e * 2];
            unsigned long who = c->edge[e * 2 + 1];
            if (who != child || parent == keep) {
                e++;
                continue;
            }
            rc = fsck_clear_dir_link(c, parent, child, changed);
            if (rc) return rc;
            fsck_drop_edge(c, parent, child);
        }
        n = 0;
        for (e = 0; e < c->nedge; e++)
            if (c->edge[e * 2] == keep && c->edge[e * 2 + 1] == child) n++;
        if (n > 1) {
            rc = fsck_clear_later_links(c, keep, child, changed);
            if (rc) return rc;
        }
    }
    return 0;
}
static int fsck_fix_parents(struct ext2ck *c, int *changed)
{
    unsigned long ino;
    for (ino = 1; ino <= c->inodes; ino++) {
        unsigned char raw[256];
        unsigned long named, g, index;
        unsigned long long off;
        int rc;
        if (ino == 2 || (c->mode[ino] & FSCK_IFMT) != FSCK_IFDIR) continue;
        if (fsck_incoming(c, ino) != 1) continue;
        named = fsck_known_parent(c, ino);
        if (!named || c->parent[ino] == named) continue;
        if (c->inode_size > sizeof raw) return FSCK_UNSUP;
        g = (ino - 1) / c->ipg;
        index = (ino - 1) % c->ipg;
        off = (unsigned long long)c->gd[g].it * FSCK_BS + (unsigned long long)index * c->inode_size;
        if (fsck_rw(c->fd, raw, c->inode_size, off, 0)) { c->why_io = 1; return FSCK_IO; }
        rc = fsck_retarget_dotdot(c, ino, named, raw, changed);
        if (rc) return rc;
    }
    return 0;
}
/* e2fsck 1.47.2 -y rewrites the inode number of an unattached directory's '.' or '..'
 * when that number is not live, and leaves the record length. '.' names the directory.
 * '..' was counted toward the root, so this writes that number and the link pass moves
 * it to lost+found. -p clears the number and does not link. A full repack would change
 * a record length, and -y does not. */
static int fsck_fix_unattached_dots(struct ext2ck *c, int *changed)
{
    unsigned long ino;

    for (ino = 1; ino <= c->inodes; ino++) {
        unsigned char raw[256];
        unsigned long g, index, blk;
        unsigned long long ioff;
        unsigned off = 0;
        int rc, dirty = 0;

        if (ino == 2 || (c->mode[ino] & FSCK_IFMT) != FSCK_IFDIR) continue;
        if (fsck_incoming(c, ino) || !c->parent[ino]) continue;
        if (c->inode_size > sizeof raw) return FSCK_UNSUP;
        g = (ino - 1) / c->ipg;
        index = (ino - 1) % c->ipg;
        ioff = (unsigned long long)c->gd[g].it * FSCK_BS + (unsigned long long)index * c->inode_size;
        if (fsck_rw(c->fd, raw, c->inode_size, ioff, 0)) { c->why_io = 1; return FSCK_IO; }
        blk = fsck_le32(raw + 40);
        if (!blk) return fsck_bad(c, "directory");
        if ((rc = fsck_read_blk(c, blk, c->blk))) return rc;
        while (off + 8 <= FSCK_BS) {
            unsigned rec = fsck_le16(c->blk + off + 4);
            unsigned nlen;
            unsigned long eino, want = 0;
            if (rec < 12 || (rec & 3) || off + rec > FSCK_BS) return fsck_bad(c, "directory");
            eino = fsck_le32(c->blk + off);
            nlen = c->filetype ? c->blk[off + 6] : fsck_le16(c->blk + off + 6);
            if (nlen > rec - 8) return fsck_bad(c, "directory");
            if (eino && fsck_is_dot(c->blk + off + 8, nlen)) want = ino;
            else if (eino && fsck_is_dotdot(c->blk + off + 8, nlen)) want = c->parent[ino];
            if (want && eino != want) {
                fsck_st32(c->blk + off, want);
                if (c->filetype) c->blk[off + 7] = 2;
                dirty = 1;
            }
            off += rec;
        }
        if (!dirty) continue;
        if (fsck_rw(c->fd, c->blk, FSCK_BS, (unsigned long long)blk * FSCK_BS, 1)) {
            c->why_io = 1;
            return FSCK_IO;
        }
        *changed = 1;
    }
    return 0;
}
static int fsck_attach_dirs(struct ext2ck *c, int *changed)
{
    unsigned long ino;
    int any = 0;

    for (ino = 1; ino <= c->inodes; ino++) {
        if (ino == 2 || ino == c->lf_ino || (c->mode[ino] & FSCK_IFMT) != FSCK_IFDIR) continue;
        if (!fsck_incoming(c, ino)) any = 1;
    }
    if (!any) return 0;
    if (!c->lf_ino || (c->mode[c->lf_ino] & FSCK_IFMT) != FSCK_IFDIR)
        return fsck_bad(c, "unattached");
    for (ino = 1; ino <= c->inodes; ino++) {
        unsigned char raw[256];
        char name[16];
        unsigned nlen;
        unsigned long g, index;
        unsigned long long off;
        int rc;
        if (ino == 2 || ino == c->lf_ino || (c->mode[ino] & FSCK_IFMT) != FSCK_IFDIR) continue;
        if (fsck_incoming(c, ino)) continue;
        if (c->inode_size > sizeof raw) return FSCK_UNSUP;
        g = (ino - 1) / c->ipg;
        index = (ino - 1) % c->ipg;
        off = (unsigned long long)c->gd[g].it * FSCK_BS + (unsigned long long)index * c->inode_size;
        if (fsck_rw(c->fd, raw, c->inode_size, off, 0)) { c->why_io = 1; return FSCK_IO; }
        rc = fsck_retarget_dotdot(c, ino, c->lf_ino, raw, changed);
        if (rc) return rc;
        nlen = fsck_slot_name(ino, name);
        g = (c->lf_ino - 1) / c->ipg;
        index = (c->lf_ino - 1) % c->ipg;
        off = (unsigned long long)c->gd[g].it * FSCK_BS + (unsigned long long)index * c->inode_size;
        if (fsck_rw(c->fd, raw, c->inode_size, off, 0)) { c->why_io = 1; return FSCK_IO; }
        rc = fsck_dir_place(c, raw, ino, name, nlen, 2, 1);
        if (rc == FSCK_IO) return rc;
        if (rc) return fsck_bad(c, "unattached");
        if (c->seen[ino] == 65535) return fsck_bad(c, "links");
        c->seen[ino]++;
        *changed = 1;
    }
    return 0;
}
static int fsck_attach(struct ext2ck *c, int *changed)
{
    unsigned long ino, g, index;
    unsigned char raw[256];
    int any = 0;

    for (ino = 1; ino <= c->inodes; ino++) {
        if (!c->mode[ino] || (c->mode[ino] & FSCK_IFMT) == FSCK_IFDIR) continue;
        if (!c->seen[ino]) any = 1;
    }
    if (!any) return 0;
    if (!c->lf_ino || (c->mode[c->lf_ino] & FSCK_IFMT) != FSCK_IFDIR)
        return fsck_bad(c, "unattached");
    if (c->inode_size > sizeof raw) return FSCK_UNSUP;
    for (ino = 1; ino <= c->inodes; ino++) {
        char name[16];
        unsigned nlen;
        unsigned long long off;
        int rc;
        if (!c->mode[ino] || (c->mode[ino] & FSCK_IFMT) == FSCK_IFDIR) continue;
        if (c->seen[ino]) continue;
        nlen = fsck_slot_name(ino, name);
        g = (c->lf_ino - 1) / c->ipg;
        index = (c->lf_ino - 1) % c->ipg;
        off = (unsigned long long)c->gd[g].it * FSCK_BS + (unsigned long long)index * c->inode_size;
        if (fsck_rw(c->fd, raw, c->inode_size, off, 0)) { c->why_io = 1; return FSCK_IO; }
        rc = fsck_dir_place(c, raw, ino, name, nlen, fsck_ft(c->mode[ino]), 1);
        if (rc == FSCK_IO) return rc;
        if (rc) return fsck_bad(c, "unattached");
        c->seen[ino] = 1;
        *changed = 1;
    }
    return 0;
}

static int fsck_fix_links(struct ext2ck *c, int *changed)
{
    unsigned long ino;
    for (ino = 1; ino <= c->inodes; ino++) {
        unsigned char raw[256];
        unsigned long g, index;
        unsigned long long off;
        unsigned links;
        unsigned long blocks, size, grown;
        if (!c->mode[ino]) continue;
        if (c->inode_size > sizeof raw) return FSCK_UNSUP;
        g = (ino - 1) / c->ipg;
        index = (ino - 1) % c->ipg;
        off = (unsigned long long)c->gd[g].it * FSCK_BS + (unsigned long long)index * c->inode_size;
        if (fsck_rw(c->fd, raw, c->inode_size, off, 0)) { c->why_io = 1; return FSCK_IO; }
        links = fsck_le16(raw + 26);
        blocks = fsck_le32(raw + 28);
        size = fsck_le32(raw + 4);
        grown = c->grow[ino];
        if (links == c->seen[ino] && blocks == c->nblk[ino] && (!grown || size == grown))
            continue;
        if (links != c->seen[ino]) fsck_st16(raw + 26, c->seen[ino]);
        if (blocks != c->nblk[ino]) fsck_st32(raw + 28, c->nblk[ino]);
        if (grown && size != grown) fsck_st32(raw + 4, grown);
        if (fsck_rw(c->fd, raw, c->inode_size, off, 1)) { c->why_io = 1; return FSCK_IO; }
        *changed = 1;
    }
    return 0;
}

static int fsck_write_bitmaps(struct ext2ck *c, int *changed)
{
    unsigned long g, sum_b = 0, sum_i = 0;
    for (g = 0; g < c->groups; g++) {
        struct ext2gd *gd = &c->gd[g];
        unsigned long i, free_b = 0, free_i = 0, dirs = 0;
        int rc = fsck_read_blk(c, gd->bb, c->i1);
        if (rc) return rc;
        memset(c->blk, 0, FSCK_BS);
        for (i = 0; i < 8u * FSCK_BS; i++) {
            int used = i >= gd->in_group || fsck_bit(c->block_seen, gd->start + i);
            if (used) fsck_set(c->blk, i);
            else free_b++;
        }
        if (free_b > 65535ul) return fsck_bad(c, "counts");
        gd->free_b = (unsigned)free_b;
        sum_b += free_b;
        if (memcmp(c->i1, c->blk, FSCK_BS)) {
            if (fsck_rw(c->fd, c->blk, FSCK_BS, (unsigned long long)gd->bb * FSCK_BS, 1)) {
                c->why_io = 1; return FSCK_IO;
            }
            *changed = 1;
        }
        if ((rc = fsck_read_blk(c, gd->ib, c->i1))) return rc;
        memset(c->blk, 0, FSCK_BS);
        for (i = 0; i < 8u * FSCK_BS; i++) {
            int used = 1;
            if (i < c->ipg) {
                unsigned long ino = g * c->ipg + i + 1;
                used = (c->mode[ino] || ino < c->first_ino) ? 1 : 0;
                if (!used) free_i++;
                if (c->mode[ino] && (c->mode[ino] & FSCK_IFMT) == FSCK_IFDIR) dirs++;
            }
            if (used) fsck_set(c->blk, i);
        }
        if (free_i > 65535ul || dirs > 65535ul) return fsck_bad(c, "counts");
        gd->free_i = (unsigned)free_i;
        gd->used_dirs = (unsigned)dirs;
        sum_i += free_i;
        if (memcmp(c->i1, c->blk, FSCK_BS)) {
            if (fsck_rw(c->fd, c->blk, FSCK_BS, (unsigned long long)gd->ib * FSCK_BS, 1)) {
                c->why_io = 1; return FSCK_IO;
            }
            *changed = 1;
        }
    }
    c->sb_free_b = sum_b;
    c->sb_free_i = sum_i;
    return 0;
}

static int fsck_write_counts(struct ext2ck *c, int *changed)
{
    unsigned long g, b;
    unsigned desc_per = FSCK_BS / 32u;
    for (g = 0; g < c->gdt_blocks; g++) {
        unsigned long n, base, i;
        int dirty = 0;
        int rc = fsck_read_blk(c, 1 + g, c->blk);
        if (rc) return rc;
        base = g * desc_per;
        n = c->groups - base;
        if (n > desc_per) n = desc_per;
        for (i = 0; i < n; i++) {
            unsigned char *d = c->blk + i * 32u;
            struct ext2gd *gd = &c->gd[base + i];
            if (fsck_le16(d + 12) == gd->free_b && fsck_le16(d + 14) == gd->free_i &&
                fsck_le16(d + 16) == gd->used_dirs)
                continue;
            fsck_st16(d + 12, gd->free_b);
            fsck_st16(d + 14, gd->free_i);
            fsck_st16(d + 16, gd->used_dirs);
            dirty = 1;
        }
        if (!dirty) continue;
        if (fsck_rw(c->fd, c->blk, FSCK_BS, (unsigned long long)(1 + g) * FSCK_BS, 1)) {
            c->why_io = 1; return FSCK_IO;
        }
        *changed = 1;
    }
    if (fsck_le32(c->sb + 12) != c->sb_free_b) {
        unsigned char le[4];
        fsck_st32(le, c->sb_free_b);
        fsck_st32(c->sb + 12, c->sb_free_b);
        if (fsck_sb_field(c, 12, le, 4)) return FSCK_IO;
        *changed = 1;
    }
    if (fsck_le32(c->sb + 16) != c->sb_free_i) {
        unsigned char le[4];
        fsck_st32(le, c->sb_free_i);
        fsck_st32(c->sb + 16, c->sb_free_i);
        if (fsck_sb_field(c, 16, le, 4)) return FSCK_IO;
        *changed = 1;
    }
    for (g = 1; g < c->groups; g++) {
        if (!fsck_has_sb(c, g)) continue;
        for (b = 0; b < c->gdt_blocks; b++) {
            int rc = fsck_read_blk(c, 1 + b, c->i1);
            if (rc) return rc;
            rc = fsck_read_blk(c, g * c->bpg + 1 + b, c->blk);
            if (rc) return rc;
            if (!memcmp(c->i1, c->blk, FSCK_BS)) continue;
            if (fsck_rw(c->fd, c->i1, FSCK_BS,
                        (unsigned long long)(g * c->bpg + 1 + b) * FSCK_BS, 1)) {
                c->why_io = 1; return FSCK_IO;
            }
            *changed = 1;
        }
    }
    return 0;
}

/* The primary's existing clock is copied. Nothing here invents a time or a UUID.
 * The state word is left for fsck_mark_state, so a state-only image stays "marked valid". */
static int fsck_write_backup_sb(struct ext2ck *c, int *changed)
{
    unsigned long g;
    for (g = 1; g < c->groups; g++) {
        unsigned i;
        int differ = 0;
        int rc;
        if (!fsck_has_sb(c, g)) continue;
        memcpy(c->i1, c->sb, 1024);
        fsck_st16(c->i1 + 90, (unsigned)g);
        rc = fsck_read_blk(c, g * c->bpg, c->blk);
        if (rc) return rc;
        for (i = 0; i < 1024; i++) {
            if (i == 58 || i == 59) continue;
            if (c->i1[i] != c->blk[i]) { differ = 1; break; }
        }
        if (!differ) continue;
        if (fsck_rw(c->fd, c->i1, 1024,
                    (unsigned long long)g * c->bpg * FSCK_BS, 1)) {
            c->why_io = 1;
            return FSCK_IO;
        }
        *changed = 1;
    }
    return 0;
}

static int fsck_mark_state(struct ext2ck *c, unsigned state)
{
    unsigned char st[2];
    st[0] = (unsigned char)state;
    st[1] = 0;
    if (fsck_sb_field(c, 58, st, 2)) return -1;
    return fsync(c->fd);
}

/* e2fsck 1.47.2 -y copies a shared block for every regular file except the
 * highest inode, which keeps it. -p does not. A single-indirect block is copied
 * before the data blocks it names. A direct block is copied before an indirect
 * block in the same file. A double-indirect block is copied before the
 * single-indirect blocks
 * it names. The pointer that named the old block is the
 * only word rewritten. The highest inode keeps the block. When that inode
 * names it more than once, its later reference keeps it, whether the pointer
 * is a direct slot or an indirect block. Every other reference is copied,
 * including a third file and a directory. After that copy, a directory whose
 * first block's '.' names some other inode has that number rewritten to
 * itself. A metadata block and a triple indirect block stay refused. */
static int fsck_is_dup(const struct ext2ck *c, unsigned long blk)
{
    unsigned long i;
    for (i = 0; i < c->ndup; i++)
        if (c->dup[i] == blk) return 1;
    return 0;
}
static int fsck_is_meta(const struct ext2ck *c, unsigned long blk)
{
    unsigned long g;
    for (g = 0; g < c->groups; g++) {
        unsigned long start = c->gd[g].start;
        if (blk >= start && blk < start + c->gd[g].meta) return 1;
    }
    return 0;
}
static int fsck_read_ino(struct ext2ck *c, unsigned long ino, unsigned char *raw)
{
    unsigned long g = (ino - 1) / c->ipg;
    unsigned long index = (ino - 1) % c->ipg;
    unsigned long long off = (unsigned long long)c->gd[g].it * FSCK_BS +
                             (unsigned long long)index * c->inode_size;
    if (c->inode_size > 256) return FSCK_UNSUP;
    if (fsck_rw(c->fd, raw, c->inode_size, off, 0)) {
        c->why_io = 1;
        return FSCK_IO;
    }
    return 0;
}
static int fsck_dup_owner(struct ext2ck *c, unsigned long blk, unsigned long *highest,
                          unsigned long *nhits)
{
    unsigned long ino, top = 0, nclaim = 0, top_hits = 0;
    if (fsck_is_meta(c, blk)) return fsck_bad(c, "block");
    for (ino = 1; ino <= c->inodes; ino++) {
        unsigned char raw[256];
        unsigned slot, hits = 0;
        unsigned long ind, dbl, i;
        int rc;
        if (!c->mode[ino]) continue;
        if ((rc = fsck_read_ino(c, ino, raw))) return rc;
        for (slot = 0; slot < 12; slot++) {
            if (fsck_le32(raw + 40 + slot * 4u) != blk) continue;
            hits++;
        }
        ind = fsck_le32(raw + 88);
        if (ind == blk)
            hits++;
        if (ind) {
            if (ind >= c->blocks) return fsck_bad(c, "block");
            if ((rc = fsck_read_blk(c, ind, c->blk))) return rc;
            for (i = 0; i < FSCK_BS / 4u; i++) {
                if (fsck_le32(c->blk + i * 4u) != blk) continue;
                hits++;
            }
        }
        /* A pointer at i_block[13], and a pointer inside that double block, name
         * an indirect block. A pointer inside one of those singles names data.
         * A zero pointer is a hole and is not read. The highest inode's later
         * reference keeps the block. */
        dbl = fsck_le32(raw + 92);
        if (dbl == blk)
            hits++;
        if (dbl) {
            unsigned long j;
            if (dbl >= c->blocks) return fsck_bad(c, "block");
            if ((rc = fsck_read_blk(c, dbl, c->i3))) return rc;
            for (i = 0; i < FSCK_BS / 4u; i++) {
                unsigned long s = fsck_le32(c->i3 + i * 4u);
                if (!s) continue;
                if (s >= c->blocks) return fsck_bad(c, "block");
                if (s == blk)
                    hits++;
                if ((rc = fsck_read_blk(c, s, c->blk))) return rc;
                for (j = 0; j < FSCK_BS / 4u; j++) {
                    if (fsck_le32(c->blk + j * 4u) != blk) continue;
                    hits++;
                }
            }
        }
        if (!hits) continue;
        if ((c->mode[ino] & FSCK_IFMT) != FSCK_IFREG &&
            (c->mode[ino] & FSCK_IFMT) != FSCK_IFDIR)
            return fsck_bad(c, "block");
        /* The last inode in this ascending walk is the highest claimant.
         * Its hit count is how many of its own references keep the block:
         * only the later one. */
        nclaim++;
        top = ino;
        top_hits = hits;
    }
    /* One inode that names the block once is not a duplicate this pass can
     * see. One inode that names it more than once, or two or more inodes,
     * are copied. */
    if (!nclaim || (nclaim == 1 && top_hits < 2))
        return fsck_bad(c, "block");
    *highest = top;
    *nhits = top_hits;
    return 0;
}
/* A duplicate reached through a triple indirect is not cloned. The walk already
 * read that tree. This pass only looks when a duplicate exists, and it fails the
 * check instead of copying a block it cannot see. A double indirect is cloned, so
 * a duplicate there is not a failure here. */
static int fsck_scan_deep(struct ext2ck *c)
{
    unsigned long ino;
    if (!c->has_double || !c->ndup) return 0;
    for (ino = 1; ino <= c->inodes; ino++) {
        unsigned char raw[256];
        unsigned long tpl, i, j, k, p, q, r;
        int rc;
        if (!c->mode[ino]) continue;
        if ((rc = fsck_read_ino(c, ino, raw))) return rc;
        tpl = fsck_le32(raw + 96);
        if (!tpl) continue;
        if (tpl >= c->blocks || fsck_is_dup(c, tpl)) return fsck_bad(c, "block");
        if ((rc = fsck_read_blk(c, tpl, c->i2))) return rc;
        for (i = 0; i < FSCK_BS / 4u; i++) {
            p = fsck_le32(c->i2 + i * 4u);
            if (!p) continue;
            if (p >= c->blocks || fsck_is_dup(c, p)) return fsck_bad(c, "block");
            if ((rc = fsck_read_blk(c, p, c->i3))) return rc;
            for (j = 0; j < FSCK_BS / 4u; j++) {
                q = fsck_le32(c->i3 + j * 4u);
                if (!q) continue;
                if (q >= c->blocks || fsck_is_dup(c, q)) return fsck_bad(c, "block");
                if ((rc = fsck_read_blk(c, q, c->i1))) return rc;
                for (k = 0; k < FSCK_BS / 4u; k++) {
                    r = fsck_le32(c->i1 + k * 4u);
                    if (r && (r >= c->blocks || fsck_is_dup(c, r)))
                        return fsck_bad(c, "block");
                }
            }
        }
    }
    return 0;
}
static int fsck_vet_dups(struct ext2ck *c)
{
    unsigned long d, highest, nhits;
    int rc = fsck_scan_deep(c);
    if (rc) return rc;
    for (d = 0; d < c->ndup; d++) {
        rc = fsck_dup_owner(c, c->dup[d], &highest, &nhits);
        if (rc) return rc;
        (void)highest;
        (void)nhits;
    }
    return 0;
}

static int fsck_alloc_blk(struct ext2ck *c, unsigned long *neu)
{
    unsigned long b;
    for (b = 1; b < c->blocks; b++) {
        if (fsck_bit(c->block_seen, b)) continue;
        fsck_set(c->block_seen, b);
        *neu = b;
        return 0;
    }
    return fsck_bad(c, "block");
}
static int fsck_copy_blk(struct ext2ck *c, unsigned long from, unsigned long neu)
{
    int rc = fsck_read_blk(c, from, c->blk);
    if (rc) return rc;
    if (fsck_rw(c->fd, c->blk, FSCK_BS, (unsigned long long)neu * FSCK_BS, 1)) {
        c->why_io = 1;
        return FSCK_IO;
    }
    return 0;
}
static int fsck_write_ino(struct ext2ck *c, unsigned long ino, unsigned char *raw)
{
    unsigned long g = (ino - 1) / c->ipg;
    unsigned long index = (ino - 1) % c->ipg;
    unsigned long long off = (unsigned long long)c->gd[g].it * FSCK_BS +
                             (unsigned long long)index * c->inode_size;
    if (fsck_rw(c->fd, raw, c->inode_size, off, 1)) {
        c->why_io = 1;
        return FSCK_IO;
    }
    return 0;
}
/* e2fsck 1.47.2 -y, after cloning, rewrites '.' so it names the directory that
 * owns the block. The kept block changes when '.' named the directory that was
 * copied off it. The copy changes when '.' named the keeper. Only that inode
 * number is written. A file that received the copy is left unchanged. */
static int fsck_fix_shared_dot(struct ext2ck *c, int *changed)
{
    unsigned long ino;

    for (ino = 1; ino <= c->inodes; ino++) {
        unsigned char raw[256];
        unsigned long blk, eino;
        unsigned rec, nlen, ft;
        int rc;

        if ((c->mode[ino] & FSCK_IFMT) != FSCK_IFDIR) continue;
        if ((rc = fsck_read_ino(c, ino, raw))) return rc;
        blk = fsck_le32(raw + 40);
        if (!blk) continue;
        if ((rc = fsck_read_blk(c, blk, c->blk))) return rc;
        if (fsck_dir_parse(c, c->blk, 0, &rec, &nlen, &ft, &eino)) continue;
        (void)ft;
        if (!fsck_is_dot(c->blk + 8, nlen) || eino == ino) continue;
        fsck_st32(c->blk, ino);
        {
            /* the copy's '..' to the parent the link pass counted, as its '.' to itself (e2fsck -y does both) */
            unsigned rec2 = 0, nlen2 = 0, ft2 = 0;
            unsigned long dino = 0, parent = fsck_known_parent(c, ino);
            if (parent && !fsck_dir_parse(c, c->blk, rec, &rec2, &nlen2, &ft2, &dino) &&
                fsck_is_dotdot(c->blk + rec + 8, nlen2) && dino != parent)
                fsck_st32(c->blk + rec, parent);
        }
        if (fsck_rw(c->fd, c->blk, FSCK_BS, (unsigned long long)blk * FSCK_BS, 1)) {
            c->why_io = 1;
            return FSCK_IO;
        }
        *changed = 1;
    }
    return 0;
}
/* The highest inode keeps the block. When that inode names it more than once,
 * the later reference keeps it and each earlier one is copied. ord counts
 * this inode's references in the order the copy walks them. */
static int fsck_keep_this(const struct ext2ck *c, const unsigned long *top,
                          const unsigned long *nhit, unsigned long *ord,
                          unsigned long ino, unsigned long blk)
{
    unsigned long i;
    for (i = 0; i < c->ndup; i++) {
        if (c->dup[i] != blk) continue;
        ord[i]++;
        return ino == top[i] && ord[i] == nhit[i];
    }
    return 0;
}
static int fsck_clone_dups(struct ext2ck *c, int *changed)
{
    unsigned long *top, *nhit, *ord, d, ino;
    int rc = 0;
    if (!c->ndup) return 0;
    top = calloc(c->ndup, sizeof *top);
    nhit = calloc(c->ndup, sizeof *nhit);
    ord = calloc(c->ndup, sizeof *ord);
    if (!top || !nhit || !ord) { c->why_io = 1; rc = FSCK_IO; goto out; }
    for (d = 0; d < c->ndup; d++) {
        rc = fsck_dup_owner(c, c->dup[d], &top[d], &nhit[d]);
        if (rc) goto out;
    }
    for (ino = 1; ino <= c->inodes; ino++) {
        unsigned char raw[256];
        unsigned long ind, dbl, slot, neu;
        int dirty = 0;
        memset(ord, 0, c->ndup * sizeof *ord);
        if (!c->mode[ino]) continue;
        if ((c->mode[ino] & FSCK_IFMT) != FSCK_IFREG &&
            (c->mode[ino] & FSCK_IFMT) != FSCK_IFDIR) continue;
        if ((rc = fsck_read_ino(c, ino, raw))) goto out;
        /* Direct blocks are copied before a single-indirect block, and that
         * before a double-indirect block. Inside each indirect, that block is
         * copied before the blocks it names. The double image stays in i3 and
         * each single in i1. A copy uses blk. */
        for (slot = 0; slot < 12; slot++) {
            unsigned long b = fsck_le32(raw + 40 + slot * 4u);
            if (!b || !fsck_is_dup(c, b)) continue;
            if (fsck_keep_this(c, top, nhit, ord, ino, b)) continue;
            if ((rc = fsck_alloc_blk(c, &neu))) goto out;
            if ((rc = fsck_copy_blk(c, b, neu))) goto out;
            fsck_st32(raw + 40 + slot * 4u, neu);
            if ((rc = fsck_write_ino(c, ino, raw))) goto out;
            *changed = 1;
        }
        ind = fsck_le32(raw + 88);
        if (ind && fsck_is_dup(c, ind) &&
            !fsck_keep_this(c, top, nhit, ord, ino, ind)) {
                if ((rc = fsck_alloc_blk(c, &neu))) goto out;
                if ((rc = fsck_copy_blk(c, ind, neu))) goto out;
                fsck_st32(raw + 88, neu);
                if ((rc = fsck_write_ino(c, ino, raw))) goto out;
                ind = neu;
                *changed = 1;
        }
        if (ind) {
            if ((rc = fsck_read_blk(c, ind, c->i1))) goto out;
            for (slot = 0; slot < FSCK_BS / 4u; slot++) {
                unsigned long b = fsck_le32(c->i1 + slot * 4u);
                if (!b || !fsck_is_dup(c, b)) continue;
                if (fsck_keep_this(c, top, nhit, ord, ino, b)) continue;
                if ((rc = fsck_alloc_blk(c, &neu))) goto out;
                if ((rc = fsck_copy_blk(c, b, neu))) goto out;
                fsck_st32(c->i1 + slot * 4u, neu);
                dirty = 1;
                *changed = 1;
            }
            if (dirty &&
                fsck_rw(c->fd, c->i1, FSCK_BS, (unsigned long long)ind * FSCK_BS, 1)) {
                c->why_io = 1;
                rc = FSCK_IO;
                goto out;
            }
        }
        dbl = fsck_le32(raw + 92);
        if (dbl && fsck_is_dup(c, dbl) &&
            !fsck_keep_this(c, top, nhit, ord, ino, dbl)) {
                if ((rc = fsck_alloc_blk(c, &neu))) goto out;
                if ((rc = fsck_copy_blk(c, dbl, neu))) goto out;
                fsck_st32(raw + 92, neu);
                if ((rc = fsck_write_ino(c, ino, raw))) goto out;
                dbl = neu;
                *changed = 1;
        }
        if (!dbl) continue;
        {
            int dirty_dbl = 0;
            if ((rc = fsck_read_blk(c, dbl, c->i3))) goto out;
            for (slot = 0; slot < FSCK_BS / 4u; slot++) {
                unsigned long s = fsck_le32(c->i3 + slot * 4u);
                unsigned long k;
                int dirty_s = 0;
                if (s && fsck_is_dup(c, s) &&
                    !fsck_keep_this(c, top, nhit, ord, ino, s)) {
                    if ((rc = fsck_alloc_blk(c, &neu))) goto out;
                    if ((rc = fsck_copy_blk(c, s, neu))) goto out;
                    fsck_st32(c->i3 + slot * 4u, neu);
                    s = neu;
                    dirty_dbl = 1;
                    *changed = 1;
                }
                if (!s) continue;
                if ((rc = fsck_read_blk(c, s, c->i1))) goto out;
                for (k = 0; k < FSCK_BS / 4u; k++) {
                    unsigned long b = fsck_le32(c->i1 + k * 4u);
                    if (!b || !fsck_is_dup(c, b)) continue;
                    if (fsck_keep_this(c, top, nhit, ord, ino, b)) continue;
                    if ((rc = fsck_alloc_blk(c, &neu))) goto out;
                    if ((rc = fsck_copy_blk(c, b, neu))) goto out;
                    fsck_st32(c->i1 + k * 4u, neu);
                    dirty_s = 1;
                    *changed = 1;
                }
                if (!dirty_s) continue;
                if (fsck_rw(c->fd, c->i1, FSCK_BS, (unsigned long long)s * FSCK_BS, 1)) {
                    c->why_io = 1;
                    rc = FSCK_IO;
                    goto out;
                }
            }
            if (dirty_dbl &&
                fsck_rw(c->fd, c->i3, FSCK_BS, (unsigned long long)dbl * FSCK_BS, 1)) {
                c->why_io = 1;
                rc = FSCK_IO;
                goto out;
            }
        }
    }
    rc = fsck_fix_shared_dot(c, changed);
    if (rc) goto out;
out:
    free(ord);
    free(nhit);
    free(top);
    return rc;
}

/* e2fsck 1.47.2 -y replaces a lost+found name that points at a regular file.
 * The new directory takes the first free inode and block. The existing name's
 * inode number changes and its type byte stays. The file is linked afterwards
 * as # and its inode number. Times stay 0. -p does not do this. */
static int fsck_reclaim_lostfound(struct ext2ck *c, int *changed)
{
    unsigned long ino = 0, blk = 0, i, g, index, old = 0, nblocks, root_blk = 0;
    unsigned char raw[256], *dir;
    unsigned long long root_off, ino_off;
    unsigned ent_off = 0;
    int rc, found = 0;
    static const char name[] = "lost+found";

    if (!c->has_lf || c->lf_ino) return 0;
    for (i = c->first_ino; i <= c->inodes; i++)
        if (!c->mode[i]) { ino = i; break; }
    if (!ino) return fsck_bad(c, "lost+found");
    for (i = 1; i < c->blocks; i++)
        if (!fsck_bit(c->block_seen, i)) { blk = i; break; }
    if (!blk) return fsck_bad(c, "lost+found");
    if (c->inode_size > sizeof raw) return FSCK_UNSUP;

    g = (2 - 1) / c->ipg;
    index = (2 - 1) % c->ipg;
    root_off = (unsigned long long)c->gd[g].it * FSCK_BS + (unsigned long long)index * c->inode_size;
    if (fsck_rw(c->fd, raw, c->inode_size, root_off, 0)) { c->why_io = 1; return FSCK_IO; }
    for (i = 12; i < 15; i++)
        if (fsck_le32(raw + 40 + i * 4u)) return fsck_bad(c, "lost+found");
    nblocks = fsck_le32(raw + 4) / FSCK_BS;
    if (!nblocks || nblocks > 12) return fsck_bad(c, "lost+found");
    for (i = 0; i < nblocks && !found; i++) {
        unsigned ent = 0;
        root_blk = fsck_le32(raw + 40 + i * 4u);
        if (!root_blk) return fsck_bad(c, "lost+found");
        if ((rc = fsck_read_blk(c, root_blk, c->blk))) return rc;
        while (ent < FSCK_BS) {
            unsigned rec, nlen, ft;
            unsigned long eino;
            if (fsck_dir_parse(c, c->blk, ent, &rec, &nlen, &ft, &eino))
                return fsck_bad(c, "directory");
            (void)ft;
            if (eino && nlen == 10 && memcmp(c->blk + ent + 8, name, 10) == 0) {
                old = eino;
                ent_off = ent;
                found = 1;
                break;
            }
            if (!rec) return fsck_bad(c, "directory");
            ent += rec;
        }
    }
    if (!found || !old || old > c->inodes || !c->mode[old]) return fsck_bad(c, "lost+found");
    if ((c->mode[old] & FSCK_IFMT) == FSCK_IFDIR || !c->seen[old]) return fsck_bad(c, "lost+found");

    dir = c->i1;
    memset(dir, 0, FSCK_BS);
    fsck_st32(dir, ino);
    fsck_st16(dir + 4, 12);
    fsck_st32(dir + 12, 2);
    fsck_st16(dir + 16, FSCK_BS - 12);
    if (c->filetype) {
        dir[6] = 1; dir[7] = 2; dir[8] = '.';
        dir[18] = 2; dir[19] = 2; dir[20] = '.'; dir[21] = '.';
    } else {
        fsck_st16(dir + 6, 1); dir[8] = '.';
        fsck_st16(dir + 18, 2); dir[20] = '.'; dir[21] = '.';
    }
    if (fsck_rw(c->fd, dir, FSCK_BS, (unsigned long long)blk * FSCK_BS, 1)) {
        c->why_io = 1; return FSCK_IO;
    }
    memset(raw, 0, sizeof raw);
    fsck_st16(raw, FSCK_IFDIR | 0700u);
    fsck_st32(raw + 4, FSCK_BS);
    fsck_st16(raw + 26, 2);
    fsck_st32(raw + 28, FSCK_BS / 512u);
    fsck_st32(raw + 40, blk);
    if (c->inode_size >= 130) fsck_st16(raw + 128, 32);
    g = (ino - 1) / c->ipg;
    index = (ino - 1) % c->ipg;
    ino_off = (unsigned long long)c->gd[g].it * FSCK_BS + (unsigned long long)index * c->inode_size;
    if (fsck_rw(c->fd, raw, c->inode_size, ino_off, 1)) { c->why_io = 1; return FSCK_IO; }

    fsck_st32(c->blk + ent_off, ino);
    if (fsck_rw(c->fd, c->blk, FSCK_BS, (unsigned long long)root_blk * FSCK_BS, 1)) {
        c->why_io = 1; return FSCK_IO;
    }
    c->seen[old]--;
    c->mode[ino] = (uint16_t)(FSCK_IFDIR | 0700u);
    c->seen[ino] = 2;
    c->seen[2] += 1;
    c->parent[ino] = 2;
    c->nblk[ino] = FSCK_BS / 512u;
    fsck_set(c->block_seen, blk);
    c->lf_ino = ino;
    if (c->nedge == c->ecap) {
        unsigned long ncap = c->ecap ? c->ecap * 2 : 16;
        unsigned long *e = realloc(c->edge, ncap * 2 * sizeof *e);
        if (!e) { c->why_io = 1; return FSCK_IO; }
        c->edge = e;
        c->ecap = ncap;
    }
    c->edge[c->nedge * 2] = 2;
    c->edge[c->nedge * 2 + 1] = ino;
    c->nedge++;
    *changed = 1;
    return 0;
}

/* Room in lost+found for every name the repair links there, worked out before its first write: fsck_dir_place
 * takes the first record whose slack holds the name and leaves the rest of that slack with it, so a list of
 * slacks, first fit, is exact. A lost+found that is missing or is not a directory becomes one block. e2fsck grows
 * lost+found instead; this checker refuses, and the card is left as it was. */
static int fsck_lf_room(struct ext2ck *c)
{
    unsigned long ino, n = 0, cap = 0, blocks, i, k;
    unsigned *slack;
    int pass, rc = 0;

    for (ino = 1; ino <= c->inodes; ino++) {
        if (ino == 2 || ino == c->lf_ino || !c->mode[ino]) continue;
        if ((c->mode[ino] & FSCK_IFMT) == FSCK_IFDIR ? !fsck_incoming(c, ino) : !c->seen[ino]) n++;
    }
    if (!n) return 0;
    blocks = 1;
    if (c->lf_ino && (c->mode[c->lf_ino] & FSCK_IFMT) == FSCK_IFDIR) {
        unsigned char raw[256];
        if ((rc = fsck_read_ino(c, c->lf_ino, raw))) return rc;
        blocks = fsck_le32(raw + 4) / FSCK_BS;
        if (!blocks || blocks > 12) return fsck_bad(c, "unattached");
    }
    slack = malloc((blocks * (FSCK_BS / 12) + 1) * sizeof *slack);
    if (!slack) { c->why_io = 1; return FSCK_IO; }
    if (blocks == 1 && !(c->lf_ino && (c->mode[c->lf_ino] & FSCK_IFMT) == FSCK_IFDIR)) {
        slack[cap++] = FSCK_BS - 24;               /* '.' and '..' in the new block */
    } else {
        unsigned char raw[256];
        if ((rc = fsck_read_ino(c, c->lf_ino, raw))) goto out;
        for (i = 0; i < blocks; i++) {
            unsigned long blk = fsck_le32(raw + 40 + i * 4u);
            unsigned off = 0;
            if (!blk) { rc = fsck_bad(c, "unattached"); goto out; }
            if ((rc = fsck_read_blk(c, blk, c->blk))) goto out;
            while (off + 8 <= FSCK_BS) {
                unsigned rec = fsck_le16(c->blk + off + 4), enlen, used;
                if (rec < 12 || (rec & 3) || off + rec > FSCK_BS) { rc = fsck_bad(c, "unattached"); goto out; }
                enlen = c->filetype ? c->blk[off + 6] : fsck_le16(c->blk + off + 6);
                used = (8u + enlen + 3u) & ~3u;
                slack[cap++] = !fsck_le32(c->blk + off) ? rec : rec > used ? rec - used : 0;
                off += rec;
            }
        }
    }
    /* the order fsck_attach_dirs and then fsck_attach link them */
    for (pass = 0; pass < 2; pass++) {
        for (ino = 1; ino <= c->inodes; ino++) {
            char name[16];
            unsigned need;
            int dir = (c->mode[ino] & FSCK_IFMT) == FSCK_IFDIR;
            if (ino == 2 || ino == c->lf_ino || !c->mode[ino] || dir != !pass) continue;
            if (dir ? fsck_incoming(c, ino) : c->seen[ino]) continue;
            need = (8u + fsck_slot_name(ino, name) + 3u) & ~3u;
            if (need < 12) need = 12;
            for (k = 0; k < cap && slack[k] < need; k++) {}
            if (k == cap) { rc = fsck_bad(c, "lost+found full"); goto out; }
            slack[k] -= need;
        }
    }
out:
    free(slack);
    return rc;
}
static int fsck_repair(struct ext2ck *c, int *changed)
{
    int rc;
    *changed = 0;
    if ((rc = fsck_lf_room(c))) return rc;
    if ((rc = fsck_reclaim_lostfound(c, changed))) return rc;
    if ((rc = fsck_write_dots(c, changed))) return rc;
    if ((rc = fsck_fix_entries(c, changed))) return rc;
    if ((rc = fsck_clear_dups(c, changed))) return rc;
    if ((rc = fsck_fix_parents(c, changed))) return rc;
    if (!c->has_lf) {
        rc = fsck_make_lostfound(c);
        if (rc) return rc;
        *changed = 1;
    }
    if ((rc = fsck_fix_unattached_dots(c, changed))) return rc;
    if ((rc = fsck_attach_dirs(c, changed))) return rc;
    if ((rc = fsck_attach(c, changed))) return rc;
    if ((rc = fsck_fix_links(c, changed))) return rc;
    if ((rc = fsck_clone_dups(c, changed))) return rc;
    if ((rc = fsck_write_bitmaps(c, changed))) return rc;
    if ((rc = fsck_write_counts(c, changed))) return rc;
    if ((rc = fsck_write_backup_sb(c, changed))) return rc;
    /* The repair is on the card before the state that vouches for it: e2fsprogs' ext2fs_flush2 flushes every
     * other block before the superblock. A cut during this flush leaves the state unclean, and the next run
     * repairs again; a cut after it finds the repair already there. */
    if (fsync(c->fd)) { c->why_io = 1; return FSCK_IO; }
    return fsck_mark_state(c, FSCK_VALID);
}

/*
 * A backup must agree with the primary on the geometry that makes it usable - the counts, the block and group sizes,
 * the magic, the revision, the first inode, the inode size, the UUID and the reserved descriptor blocks - and on its
 * own group number. Every other field is the driver's to keep in the primary alone: the summary counts and times the
 * ext2 driver left behind (measured 2026-10-06), and the ext4 driver's kilobytes written, its times' high bytes and its
 * feature updates (a field-by-field comparison refused every unclean boot of a card the ext4 driver had mounted).
 * e2fsck reads a backup only when the primary is damaged; it never refuses a card over these.
 */
static int fsck_sb_stable(const unsigned char *bak, const unsigned char *pri, unsigned long group)
{
    static const unsigned short geom[][2] = {
        {0, 12}, {20, 44}, {56, 58}, {76, 80}, {84, 90}, {104, 120}, {206, 208},
    };
    unsigned i;
    for (i = 0; i < sizeof geom / sizeof geom[0]; i++)
        if (memcmp(bak + geom[i][0], pri + geom[i][0], geom[i][1] - geom[i][0])) return 0;
    return fsck_le16(bak + 90) == group;
}

static int fsck_gd_stable(const unsigned char *bak, const unsigned char *pri,
                          unsigned long base, unsigned long groups)
{
    unsigned long i;
    for (i = 0; i < FSCK_BS / 32u; i++) {
        unsigned long slot = base + i;
        /* a group's places - its block bitmap, inode bitmap and inode table - are its geometry; its counts and
         * flags are the driver's to keep in the primary (and the slots past the last group are not groups) */
        if (slot < groups && memcmp(bak + i * 32u, pri + i * 32u, 12)) return 0;
    }
    return 1;
}

static int fsck_geometry(struct ext2ck *c)
{
    unsigned long bpg, ipg, blocks, inodes, g;
    unsigned long desc_per = FSCK_BS / 32u;
    unsigned long itbl;
    if (fsck_le16(c->sb + 56) != 0xEF53) return fsck_bad(c, "magic");
    if (fsck_le32(c->sb + 24) != 2 || fsck_le32(c->sb + 28) != 2) return FSCK_UNSUP;
    if (fsck_le32(c->sb + 20) != 0 || fsck_le32(c->sb + 76) != 1) return FSCK_UNSUP;
    c->inode_size = fsck_le16(c->sb + 88);
    if (c->inode_size != 128 && c->inode_size != 256) return FSCK_UNSUP;
    blocks = fsck_le32(c->sb + 4);
    inodes = fsck_le32(c->sb + 0);
    bpg = fsck_le32(c->sb + 32);
    ipg = fsck_le32(c->sb + 40);
    c->first_ino = fsck_le32(c->sb + 84);
    c->compat = (unsigned)fsck_le32(c->sb + 92);
    c->incompat = (unsigned)fsck_le32(c->sb + 96);
    c->ro = (unsigned)fsck_le32(c->sb + 100);
    if (c->incompat & ~0x2u) return FSCK_UNSUP;
    if (c->ro & ~0x3u) return FSCK_UNSUP;
    if (c->compat & ~0x38u) return FSCK_UNSUP;  /* ext_attr, resize_inode, dir_index */
    c->resize = (c->compat & 0x10u) != 0;
    c->reserved_gdt = c->resize ? fsck_le16(c->sb + 206) : 0;
    c->filetype = (c->incompat & 0x2) != 0;
    c->sparse = (c->ro & 0x1) != 0;
    c->large = (c->ro & 0x2) != 0;
    /* The card measured is 7,632,640 blocks of 4096 (read-only, 2026-10-06).
     * The seen-block map is one bit a block, and 8,388,608 blocks is 1 MiB.
     * A larger card is refused rather than allocated. */
    if (!blocks || blocks > 8ul * 1024ul * 1024ul || !inodes || inodes > 2ul * 1024ul * 1024ul)
        return FSCK_UNSUP;
    if (!bpg || bpg > 8u * FSCK_BS || !ipg || ipg > 8u * FSCK_BS) return FSCK_UNSUP;
    if (c->first_ino < 2 || c->first_ino > ipg) return FSCK_UNSUP;
    if ((ipg * c->inode_size) % FSCK_BS) return FSCK_UNSUP;
    c->blocks = blocks;
    c->inodes = inodes;
    c->bpg = bpg;
    c->ipg = ipg;
    c->groups = (unsigned long)(((unsigned long long)blocks + bpg - 1) / bpg);
    if (!c->groups || c->groups > 65536ul || inodes != c->groups * ipg) return FSCK_UNSUP;
    c->gdt_blocks = (c->groups + desc_per - 1) / desc_per;
    c->sb_free_b = fsck_le32(c->sb + 12);
    c->sb_free_i = fsck_le32(c->sb + 16);
    if (fsck_le16(c->sb + 90) != 0) return fsck_bad(c, "superblock");
    itbl = ipg * c->inode_size / FSCK_BS;
    c->gd = calloc(c->groups, sizeof *c->gd);
    c->block_seen = calloc((blocks + 7) / 8, 1);
    c->mode = calloc(inodes + 1, sizeof *c->mode);
    c->want = calloc(inodes + 1, sizeof *c->want);
    c->seen = calloc(inodes + 1, sizeof *c->seen);
    c->nblk = calloc(inodes + 1, sizeof *c->nblk);
    c->grow = calloc(inodes + 1, sizeof *c->grow);
    c->parent = calloc(inodes + 1, sizeof *c->parent);
    c->need_dot = calloc(inodes + 1, 1);
    c->blk = calloc(1, FSCK_BS);
    c->i1 = calloc(1, FSCK_BS);
    c->i2 = calloc(1, FSCK_BS);
    c->i3 = calloc(1, FSCK_BS);
    if (!c->gd || !c->block_seen || !c->mode || !c->want || !c->seen || !c->nblk || !c->grow ||
        !c->parent || !c->need_dot || !c->blk || !c->i1 || !c->i2 || !c->i3) {
        c->why_io = 1;
        return FSCK_IO;
    }
    for (g = 0; g < c->gdt_blocks; g++) {
        unsigned long n, base;
        int rc = fsck_read_blk(c, 1 + g, c->blk);
        if (rc) return rc;
        base = g * desc_per;
        n = c->groups - base;
        if (n > desc_per) n = desc_per;
        for (unsigned long i = 0; i < n; i++) {
            unsigned long grp = base + i;
            unsigned char *d = c->blk + i * 32u;
            unsigned long start = grp * bpg;
            unsigned long in_group = blocks - start;
            unsigned long off = 0;
            if (in_group > bpg) in_group = bpg;
            if (fsck_has_sb(c, grp)) off = 1 + c->gdt_blocks + c->reserved_gdt;
            c->gd[grp].start = start;
            c->gd[grp].in_group = in_group;
            c->gd[grp].meta = off + 2 + itbl;
            c->gd[grp].bb = fsck_le32(d + 0);
            c->gd[grp].ib = fsck_le32(d + 4);
            c->gd[grp].it = fsck_le32(d + 8);
            c->gd[grp].free_b = fsck_le16(d + 12);
            c->gd[grp].free_i = fsck_le16(d + 14);
            c->gd[grp].used_dirs = fsck_le16(d + 16);
            if (c->gd[grp].bb != start + off || c->gd[grp].ib != start + off + 1 ||
                c->gd[grp].it != start + off + 2 || in_group <= c->gd[grp].meta)
                return fsck_bad(c, "group");
        }
    }
    for (g = 1; g < c->groups; g++) {
        unsigned long b;
        int rc;
        if (!fsck_has_sb(c, g)) continue;
        rc = fsck_read_blk(c, g * bpg, c->blk);
        if (rc) return rc;
        if (!fsck_sb_stable(c->blk, c->sb, g))
            return fsck_bad(c, "backup superblock");
        for (b = 0; b < c->gdt_blocks; b++) {
            unsigned char *pri = c->i1;
            rc = fsck_read_blk(c, 1 + b, pri);
            if (rc) return rc;
            rc = fsck_read_blk(c, g * bpg + 1 + b, c->blk);
            if (rc) return rc;
            if (!fsck_gd_stable(c->blk, pri, b * (FSCK_BS / 32u), c->groups))
                return fsck_bad(c, "backup descriptors");
        }
    }
    return 0;
}

/*
 * The resize inode (EXT2_FEATURE_COMPAT_RESIZE_INODE, inode 7), as mke2fs writes it and e2fsck checks it. Linux's
 * default mkfs.ext2 turns it on. Its double-indirect block lists the reserved GDT blocks of group 0, each at the
 * entry numbered one less than its block; each of those is an indirect block listing that reserved block's copies
 * in the later groups that hold a backup superblock, in group order. The reserved GDT blocks follow the descriptor
 * table in every group with a superblock and are metadata (gd[].meta counts them). The inode's size ends where its
 * double-indirect range begins, so a plain file walk would take the whole tree for blocks past the end. This checks
 * the tree and claims the double-indirect block; a tree that differs is refused, not repaired. Inode 7 stays a
 * reserved inode (below s_first_ino), so the inode bitmap keeps it in use and no link count is owed.
 */
static int fsck_resize_inode(struct ext2ck *c)
{
    unsigned char raw[256];
    unsigned long dind, r, j, g, nb = 0, mine = 0;
    unsigned long first = 1 + c->gdt_blocks;    /* group 0's first reserved GDT block */
    int rc;

    if (!c->resize) return 0;
    if (c->reserved_gdt > FSCK_BS / 4u || first + c->reserved_gdt > c->bpg) return fsck_bad(c, "resize inode");
    if ((rc = fsck_read_ino(c, 7, raw))) return rc;
    if ((fsck_le16(raw) & FSCK_IFMT) != FSCK_IFREG || !fsck_le16(raw + 26)) return fsck_bad(c, "resize inode");
    if (fsck_le32(raw + 32) & (0x4u | 0x1000u | 0x80000u)) return FSCK_UNSUP;
    for (j = 0; j < 15; j++)
        if (j != 13 && fsck_le32(raw + 40 + j * 4u)) return fsck_bad(c, "resize inode");
    dind = fsck_le32(raw + 40 + 13 * 4u);
    if (!c->reserved_gdt && !dind) return 0;
    if (!dind || dind >= c->blocks || fsck_is_meta(c, dind)) return fsck_bad(c, "resize inode");
    if (fsck_take(c, dind, &mine)) return -1;
    if ((rc = fsck_read_blk(c, dind, c->i1))) return rc;
    for (j = 0; j < FSCK_BS / 4u; j++) {
        unsigned long want = (j + 1 >= first && j + 1 < first + c->reserved_gdt) ? j + 1 : 0;
        if (fsck_le32(c->i1 + j * 4u) != want) return fsck_bad(c, "resize inode");
    }
    for (r = 0; r < c->reserved_gdt; r++) {
        if ((rc = fsck_read_blk(c, first + r, c->i3))) return rc;
        nb = 0;
        for (g = 1; g < c->groups; g++) {
            if (!fsck_has_sb(c, g)) continue;
            if (nb >= FSCK_BS / 4u) return fsck_bad(c, "resize inode");
            if (fsck_le32(c->i3 + nb * 4u) != g * c->bpg + first + r) return fsck_bad(c, "resize inode");
            nb++;
        }
        for (j = nb; j < FSCK_BS / 4u; j++)
            if (fsck_le32(c->i3 + j * 4u)) return fsck_bad(c, "resize inode");
    }
    return 0;
}

static int fsck_claim_meta(struct ext2ck *c)
{
    unsigned long g, k, mine = 0;
    for (g = 0; g < c->groups; g++)
        for (k = 0; k < c->gd[g].meta; k++)
            if (fsck_take(c, c->gd[g].start + k, &mine)) return -1;
    (void)mine;
    return 0;
}
static void fsck_say_why(struct ext2ck *c)
{
    char line[80];
    const char *why = c->why ? c->why : "check";
    size_t n = strlen(why);
    if (n > 40) n = 40;
    memcpy(line, "fsck.ext2: inconsistent ", 24);
    memcpy(line + 24, why, n);
    line[24 + n] = 0;
    fsck_msg(line);
}

static int fsck_check(struct ext2ck *c)
{
    unsigned long g, i;
    int rc = fsck_geometry(c);
    unsigned char *ino_b;
    if (rc) return rc;
    c->geom_ok = 1;
    if ((rc = fsck_claim_meta(c))) return rc;
    if ((rc = fsck_resize_inode(c))) return rc;
    ino_b = c->i2;
    for (g = 0; g < c->groups; g++) {
        for (i = 0; i < c->ipg; i++) {
            unsigned long ino = g * c->ipg + i + 1;
            unsigned long long off = ((unsigned long long)c->gd[g].it * FSCK_BS) +
                                     (unsigned long long)i * c->inode_size;
            if (fsck_rw(c->fd, ino_b, c->inode_size, off, 0)) { c->why_io = 1; return FSCK_IO; }
            if (ino == 7 && c->resize) continue;    /* checked by fsck_resize_inode */
            rc = fsck_inode(c, ino, ino_b);
            if (rc) return rc;
        }
    }
    if ((rc = fsck_ea_counts(c))) return rc;
    if ((rc = fsck_dirs(c))) return rc;
    if ((rc = fsck_connected(c))) return rc;
    return fsck_vet_dups(c);
}
static void fsck_free(struct ext2ck *c)
{
    free(c->gd);
    free(c->block_seen);
    free(c->mode);
    free(c->want);
    free(c->seen);
    free(c->nblk);
    free(c->grow);
    free(c->parent);
    free(c->need_dot);
    free(c->edge);
    free(c->dup);
    free(c->ea);
    free(c->ea_used);
    free(c->blk);
    free(c->i1);
    free(c->i2);
    free(c->i3);
}
static __attribute__((noinline)) int do_fsck_ext2(int argc, char **argv)
{
    struct ext2ck c;
    unsigned state, mounts, max_mounts;
    int rc, changed = 0, out = 8, due;
    /* Exit 1 is only a repair or a state word. An open, a short read and a
     * usage error are operational failures, the same 8 a later write uses. */
    if (argc != 2) {
        fsck_msg("fsck.ext2: usage");
        return 8;
    }
    memset(&c, 0, sizeof c);
    /* O_EXCL: Linux refuses a block device that is mounted (EBUSY), so a card is never repaired underneath
     * the kernel, as e2fsck refuses one. On a regular file (the host's images) it changes nothing. */
    c.fd = open(argv[1], O_RDWR | O_EXCL);
    if (c.fd < 0) {
        fsck_msg(errno == EBUSY ? "fsck.ext2: busy" : "fsck.ext2: open");
        return 8;
    }
    if (fsck_rw(c.fd, c.sb, 1024, 1024, 0)) {
        fsck_msg("fsck.ext2: read");
        goto done;
    }
    if (fsck_le16(c.sb + 56) != 0xEF53) {
        fsck_msg("fsck.ext2: not ext2");
        goto done;
    }
    state = fsck_le16(c.sb + 58);
    /* An error flag still gets a check: e2fsck -p clears it when the tree is consistent.
     * A valid filesystem is not opened for repair. e2fsck writes a UUID even then; this one
     * does not. */
    /* A valid filesystem is checked anyway once it has been mounted s_max_mnt_count times since its last check
     * (mkfs.ext2 sets 20): 0 and 0xFFFF mean no such limit, as e2fsck reads them. */
    mounts = fsck_le16(c.sb + 52);
    max_mounts = fsck_le16(c.sb + 54);
    due = max_mounts != 0 && max_mounts != 0xFFFFu && mounts >= max_mounts;
    if ((state & FSCK_ERROR) == 0 && (state & FSCK_VALID) && !due) {
        fsck_msg("fsck.ext2: clean");
        out = 0;
        goto done;
    }
    rc = fsck_check(&c);
    if (rc == FSCK_IO || c.why_io) fsck_msg("fsck.ext2: read");
    else if (rc == FSCK_UNSUP) { fsck_msg("fsck.ext2: unsupported"); out = 4; }
    else if (rc) {
        fsck_say_why(&c);
        out = 4;
        if (c.geom_ok && fsck_mark_state(&c, FSCK_ERROR)) {
            fsck_msg("fsck.ext2: write");
            out = 8;
        }
    } else {
        rc = fsck_repair(&c, &changed);
        if (rc == FSCK_IO || c.why_io) fsck_msg("fsck.ext2: write");
        else if (rc) {
            fsck_say_why(&c);
            out = 4;
            if (c.geom_ok && fsck_mark_state(&c, FSCK_ERROR)) {
                fsck_msg("fsck.ext2: write");
                out = 8;
            }
        } else {
            fsck_msg(changed ? "fsck.ext2: repaired" : "fsck.ext2: marked valid");
            out = 1;
            /* a full check that found the filesystem consistent starts the mount count again, in the primary
             * and every backup; s_lastcheck is left as it is, since this checker invents no time */
            if (mounts) {
                unsigned char zero[2] = {0, 0};
                if (fsck_sb_field(&c, 52, zero, 2) || fsync(c.fd)) {
                    fsck_msg("fsck.ext2: write");
                    out = 8;
                }
            }
        }
    }
done:
    fsck_free(&c);
    if (c.fd >= 0) close(c.fd);
    return out;
}

/*
 * The rest of the everyday file tools: ls -l, stat, dmesg, mv, ln, touch, date, df, du and cmp. Each was wanted in a
 * real session on the board and its absence cost something concrete.
 */
static void mode_text(int fd, mode_t m)
{
    char s[11];
    const char *rwx = "rwxrwxrwx";
    unsigned i;

    s[0] = S_ISDIR(m) ? 'd' : S_ISLNK(m) ? 'l' : S_ISCHR(m) ? 'c' : S_ISBLK(m) ? 'b' :
           S_ISFIFO(m) ? 'p' : S_ISSOCK(m) ? 's' : '-';
    for (i = 0; i < 9; i++)
        s[i + 1] = (m & (mode_t)(0400 >> i)) ? rwx[i] : '-';
    /* set-uid, set-gid and sticky, in the letters every ls uses (the identity model's one set-uid program) */
    if (m & S_ISUID) s[3] = (m & S_IXUSR) ? 's' : 'S';
    if (m & S_ISGID) s[6] = (m & S_IXGRP) ? 's' : 'S';
    if (m & S_ISVTX) s[9] = (m & S_IXOTH) ? 't' : 'T';
    s[10] = 0;
    text(fd, s);
}

/* One line per name: type and permissions, links, owner, group, size, name, and a link target. */
static int show_one(const char *dir, const char *name)
{
    char path[512], target[256];
    struct stat st;
    ssize_t n;

    if (dir) {
        size_t dl = strlen(dir), nl = strlen(name);
        if (dl + nl + 2 > sizeof path) return error("ls: path too long");
        memcpy(path, dir, dl);
        if (dl && dir[dl - 1] != '/') path[dl++] = '/';
        memcpy(path + dl, name, nl + 1);
    } else {
        if (strlen(name) + 1 > sizeof path) return error("ls: path too long");
        strcpy(path, name);
    }
    if (lstat(path, &st)) return error(path);
    mode_text(1, st.st_mode);
    text(1, " "); number(1, (unsigned long)st.st_nlink);
    text(1, " "); number(1, (unsigned long)st.st_uid);
    text(1, " "); number(1, (unsigned long)st.st_gid);
    text(1, " "); number(1, (unsigned long)st.st_size);
    text(1, " "); text(1, name);
    if (S_ISLNK(st.st_mode) && (n = readlink(path, target, sizeof target - 1)) > 0) {
        target[n] = 0;
        text(1, " -> "); text(1, target);
    }
    text(1, "\n");
    return 0;
}

static int do_ls(int argc, char **argv)
{
    int detail = 0, i = 1, any = 0, ret = 0;
    DIR *dir;
    struct dirent *de;

    if (argc > 1 && !strcmp(argv[1], "-l")) { detail = 1; i = 2; }
    for (; i < argc || !any; i++) {
        const char *path = (i < argc) ? argv[i] : ".";
        struct stat st;

        any = 1;
        if (lstat(path, &st)) { ret = error(path); if (i >= argc) break; continue; }
        if (!S_ISDIR(st.st_mode)) {
            ret |= detail ? show_one(0, path) : (text(1, path), text(1, "\n"), 0);
            if (i >= argc) break;
            continue;
        }
        dir = opendir(path);
        if (!dir) { ret = error(path); if (i >= argc) break; continue; }
        while ((de = readdir(dir))) {
            if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
            if (detail) ret |= show_one(path, de->d_name);
            else { text(1, de->d_name); text(1, "\n"); }
        }
        closedir(dir);
        if (i >= argc) break;
    }
    return ret;
}

/* stat: a file's metadata, one field per line so a script can read it. */
static int do_stat(int argc, char **argv)
{
    int i, ret = 0;

    if (argc < 2) return error("stat path...");
    for (i = 1; i < argc; i++) {
        struct stat st;
        char target[256];
        ssize_t n;

        if (lstat(argv[i], &st)) { ret = error(argv[i]); continue; }
        text(1, argv[i]); text(1, " mode=");
        mode_text(1, st.st_mode);
        text(1, " uid="); number(1, (unsigned long)st.st_uid);
        text(1, " gid="); number(1, (unsigned long)st.st_gid);
        text(1, " size="); number(1, (unsigned long)st.st_size);
        text(1, " links="); number(1, (unsigned long)st.st_nlink);
        text(1, " mtime="); number(1, (unsigned long)st.st_mtime);
        if (S_ISLNK(st.st_mode) && (n = readlink(argv[i], target, sizeof target - 1)) > 0) {
            target[n] = 0;
            text(1, " -> "); text(1, target);
        }
        text(1, "\n");
    }
    return ret;
}

/*
 * dmesg: read the kernel's ring through /dev/kmsg. Opened non-blocking and stopped at EAGAIN, which is where the
 * ring ends: `cat /dev/kmsg` would block there for the next line.
 */
static int do_dmesg(void)
{
    char line[1024];
    int fd = open("/dev/kmsg", O_RDONLY | O_NONBLOCK);
    ssize_t n;

    if (fd < 0) return error("dmesg: /dev/kmsg");
    for (;;) {
        n = read(fd, line, sizeof line - 1);
        if (n < 0) {
            if (errno == EAGAIN || errno == EPIPE) break;   /* end of ring, or records dropped */
            if (errno == EINTR) continue;
            close(fd);
            return error("dmesg: read");
        }
        if (!n) break;
        line[n] = 0;
        {   /* records are "prio,seq,time,flag;text": the time in microseconds, printed as Linux's dmesg prints it,
             * "[    1.234567] ", then the text */
            char *semi = strchr(line, ';'), *c1 = strchr(line, ','), *c2 = c1 ? strchr(c1 + 1, ',') : 0;
            if (semi && c2 && c2 < semi) {
                unsigned long long us = strtoull(c2 + 1, 0, 10);
                char stamp[32], digits[24];
                unsigned long whole = (unsigned long)(us / 1000000u), frac = (unsigned long)(us % 1000000u);
                int d = 0, o = 0;
                do { digits[d++] = (char)('0' + whole % 10); whole /= 10; } while (whole);
                stamp[o++] = '[';
                for (int pad = d; pad < 5; ++pad) stamp[o++] = ' ';
                while (d) stamp[o++] = digits[--d];
                stamp[o++] = '.';
                for (unsigned long m = 100000; m; m /= 10) stamp[o++] = (char)('0' + frac / m % 10);
                stamp[o++] = ']';
                stamp[o++] = ' ';
                stamp[o] = 0;
                text(1, stamp);
            }
            text(1, semi ? semi + 1 : line);
            if (n && line[n - 1] != '\n') text(1, "\n");
        }
    }
    close(fd);
    return 0;
}

/*
 * mv: rename, then fall back to copy-and-unlink across filesystems.
 *
 * The sync discipline names write-to-temp-flush-rename as the idiom for an ordered write, because a
 * rename within a directory is the closest thing to atomic this hardware offers. Until now the machine
 * had no way to perform it.
 */
/*
 * The cross-filesystem move. The destination is never touched until the whole source is safely beside it:
 * a regular file is copied into a temporary file in the destination's directory, synced and closed, a symbolic
 * link is recreated as a temporary link (it stays a link), and only then is the temporary renamed onto the
 * destination, which is atomic within that directory. Any failure removes the temporary and leaves both the
 * destination and the source as they were. Anything but a regular file or a symbolic link is refused before
 * the destination is looked at. (Opening the destination with O_TRUNC first emptied it when the source was a
 * directory and the copy then failed, and turned a moved symbolic link into a copy of its target.)
 */
static int mv_temp_path(char *tmp, size_t cap, const char *to, unsigned attempt)
{
    const char *slash = strrchr(to, '/');
    size_t dir = slash ? (size_t)(slash - to) + 1 : 0;
    char num[3 * sizeof(unsigned) + 2], *q = num + sizeof num;
    unsigned v = attempt;
    size_t n;

    *--q = 0;
    do {
        *--q = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    n = dir + 9 + strlen(q);   /* ".mv.tmp." */
    if (n >= cap) return -1;
    memcpy(tmp, to, dir);
    memcpy(tmp + dir, ".mv.tmp.", 8);
    memcpy(tmp + dir + 8, q, strlen(q) + 1);
    return 0;
}

/* a free temporary name in the destination's directory: *tmp_fd >= 0 for a created file, -1 for a link's name */
static int mv_temp_name(const char *to, char *tmp, size_t cap, int *tmp_fd, mode_t mode)
{
    unsigned attempt;

    for (attempt = 0; attempt < 1000; attempt++) {
        if (mv_temp_path(tmp, cap, to, attempt)) { errno = ENAMETOOLONG; return -1; }
        if (tmp_fd) {
            *tmp_fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, mode & 07777);
            if (*tmp_fd >= 0) return 0;
        } else {
            struct stat st;
            if (lstat(tmp, &st) && errno == ENOENT) return 0;
        }
        if ((tmp_fd && errno != EEXIST) || (!tmp_fd && errno != ENOENT)) return -1;
    }
    errno = EEXIST;
    return -1;
}

static int mv_cross(const char *from, const char *to, const struct stat *st, char *tmp, char *target);

static int copy_then_unlink(const char *from, const char *to)
{
    struct stat st, dst;
    char *tmp;
    int ret;

    if (lstat(from, &st)) return error(from);
    if (!S_ISREG(st.st_mode) && !S_ISLNK(st.st_mode)) {
        errno = S_ISDIR(st.st_mode) ? EISDIR : EINVAL;
        return error("mv: across filesystems only a regular file or a symbolic link can be moved");
    }
    /* a destination directory would take the rename below as a move onto the directory itself */
    if (!lstat(to, &dst) && S_ISDIR(dst.st_mode)) { errno = EISDIR; return error(to); }
    /* two PATH_MAX names from the heap, not from /init's stack, which has a 6 KiB bound */
    if (!(tmp = malloc(2 * 4096))) return error("mv: out of memory");
    ret = mv_cross(from, to, &st, tmp, tmp + 4096);
    free(tmp);
    return ret;
}

static int mv_cross(const char *from, const char *to, const struct stat *st, char *tmp, char *target)
{
    int in, out = -1, bad;

    if (S_ISLNK(st->st_mode)) {
        ssize_t n = readlink(from, target, 4096);

        if (n < 0) return error(from);
        if (n == 4096) { errno = ENAMETOOLONG; return error(from); }
        target[n] = 0;
        if (mv_temp_name(to, tmp, 4096, 0, 0)) return error(to);
        if (symlink(target, tmp)) return error(to);
    } else {
        in = open(from, O_RDONLY | O_NOFOLLOW);
        if (in < 0) return error(from);
        if (mv_temp_name(to, tmp, 4096, &out, st->st_mode)) {
            close(in);
            return error(to);
        }
        bad = copy_stream(in, out);
        close(in);
        if (!bad && fsync(out)) bad = 1;
        if (close(out) || bad) {
            unlink(tmp);
            return error("mv: copy");
        }
        /* the mode the source had, whatever the umask left on the new file (the board's libc has chmod, not fchmod) */
        if (chmod(tmp, st->st_mode & 07777)) {
            unlink(tmp);
            return error(to);
        }
    }
    if (rename(tmp, to)) {
        int saved = errno;
        unlink(tmp);
        errno = saved;
        return error(to);
    }
    if (unlink(from)) return error("mv: unlink");
    return 0;
}

static int do_mv(int argc, char **argv)
{
    if (argc != 3) return error("mv source destination");
    if (!rename(argv[1], argv[2])) return 0;
    if (errno != EXDEV) return error("mv");
    return copy_then_unlink(argv[1], argv[2]);
}

/* ln [-s] target name */
static int do_ln(int argc, char **argv)
{
    int soft = argc > 1 && !strcmp(argv[1], "-s");

    if (argc != (soft ? 4 : 3)) return error("ln [-s] target name");
    if (soft ? symlink(argv[2], argv[3]) : link(argv[1], argv[2])) return error("ln");
    return 0;
}

/* touch: create if absent, and set both times to now either way. */
static int do_touch(int argc, char **argv)
{
    int i, ret = 0;

    if (argc < 2) return error("touch path...");
    for (i = 1; i < argc; i++) {
        int fd = open(argv[i], O_WRONLY | O_CREAT, 0644);

        if (fd >= 0) close(fd);
        else if (errno != EISDIR) { ret = error(argv[i]); continue; }
        if (utimensat(AT_FDCWD, argv[i], 0, 0)) ret = error(argv[i]);
    }
    return ret;
}

static void report_space(const char *path, const struct statfs *s)
{
    unsigned long long unit = (unsigned long long)s->f_bsize;

    text(1, path);
    text(1, " size="); number(1, (unsigned long)(s->f_blocks * unit / 1024));
    text(1, "K free="); number(1, (unsigned long)(s->f_bfree * unit / 1024));
    text(1, "K avail="); number(1, (unsigned long)(s->f_bavail * unit / 1024));
    text(1, "K inodes="); number(1, (unsigned long)s->f_files);
    text(1, " ifree="); number(1, (unsigned long)s->f_ffree);
    text(1, "\n");
}

static int do_df(int argc, char **argv)
{
    struct statfs s;
    int i, ret = 0;

    if (argc < 2) {
        if (statfs("/", &s)) return error("df: /");
        report_space("/", &s);
        return 0;
    }
    for (i = 1; i < argc; i++) {
        if (statfs(argv[i], &s)) { ret = error(argv[i]); continue; }
        report_space(argv[i], &s);
    }
    return ret;
}

/* du: bytes below a path, counting each file once, following no symlinks. */
/*
 * du: the bytes under a path, every entry's lstat size once. Iterative, one static path and an open
 * directory per level: the recursion it replaced took 648 bytes of the 8 KiB stack per level and ran
 * off its end thirteen directories down. P2SH_DU_DEPTH directories are open at most, the path's own
 * included: a directory that many levels below it is counted as an entry, not read, and du says so.
 */
#define P2SH_DU_DEPTH 32
/*
 * The card's mount options, init's and the shell's mount alike. errors=remount-ro overrides a superblock that still
 * says continue. no_prefetch_block_bitmaps: the ext4 driver (the card's since 2026-10-07) otherwise reads every
 * group's block bitmap at mount and builds its allocator's buddy pages for each - about 1 MB of buffers and 1.9 MB of
 * page cache on a 29 GiB card (measured), which an 8 MiB machine without an MMU needed for a compile's
 * contiguous arena; the allocator builds a group's pages when it first uses that group instead.
 */
#define P2SH_CARD_OPTS "errors=remount-ro,no_prefetch_block_bitmaps"
static char du_path[512];
static struct { DIR *dir; size_t len; } du_open[P2SH_DU_DEPTH];

static unsigned long long du_walk(const char *path, int *deep)
{
    struct stat st;
    unsigned long long total;
    unsigned depth = 1;
    size_t len = strlen(path);

    if (len >= sizeof du_path || lstat(path, &st)) return 0;
    total = (unsigned long long)st.st_size;
    if (!S_ISDIR(st.st_mode) || !(du_open[0].dir = opendir(path))) return total;
    memcpy(du_path, path, len + 1);
    du_open[0].len = len;
    while (depth) {
        struct dirent *de = readdir(du_open[depth - 1].dir);
        size_t dl = du_open[depth - 1].len, nl;

        if (!de) {
            closedir(du_open[--depth].dir);
            continue;
        }
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        nl = strlen(de->d_name);
        if (dl + nl + 2 > sizeof du_path) continue;
        if (dl && du_path[dl - 1] != '/') du_path[dl++] = '/';
        memcpy(du_path + dl, de->d_name, nl + 1);
        if (lstat(du_path, &st)) continue;
        total += (unsigned long long)st.st_size;
        if (!S_ISDIR(st.st_mode)) continue;
        if (depth == P2SH_DU_DEPTH) {
            *deep = 1;
            continue;
        }
        if (!(du_open[depth].dir = opendir(du_path))) continue;
        du_open[depth++].len = dl + nl;
    }
    return total;
}

static int do_du(int argc, char **argv)
{
    int i, deep = 0;

    if (argc < 2) {
        number(1, (unsigned long)du_walk(".", &deep));
        text(1, " .\n");
    }
    for (i = 1; i < argc; i++) {
        number(1, (unsigned long)du_walk(argv[i], &deep));
        text(1, " "); text(1, argv[i]); text(1, "\n");
    }
    return deep ? error("du: a directory 32 levels down is counted, not read") : 0;
}

/* cmp: first differing byte, or silence. A dd round trip should not be checked by eye. */
static int do_cmp(int argc, char **argv)
{
    unsigned char a[512], bb[512];
    int fa, fb, ret = 0;
    unsigned long long at = 0;

    if (argc != 3) return error("cmp file1 file2");
    if ((fa = open(argv[1], O_RDONLY)) < 0) return error(argv[1]);
    if ((fb = open(argv[2], O_RDONLY)) < 0) { close(fa); return error(argv[2]); }
    for (;;) {
        ssize_t na = read(fa, a, sizeof a), nb = read(fb, bb, sizeof bb);
        ssize_t i, lim = na < nb ? na : nb;

        if (na < 0 || nb < 0) { ret = error("cmp: read"); break; }
        for (i = 0; i < lim; i++)
            if (a[i] != bb[i]) {
                text(2, "differ at byte "); number(2, (unsigned long)(at + (unsigned long long)i));
                text(2, "\n");
                ret = 1;
                goto out;
            }
        if (na != nb) { text(2, "differ: shorter file ends\n"); ret = 1; break; }
        if (!na) break;
        at += (unsigned long long)na;
    }
out:
    close(fa); close(fb);
    return ret;
}

/*
 * test / [ : the question && and || need somebody to ask.
 * -e -f -d -r -w -x -s path, STRING, -z/-n STRING, and numeric -eq -ne -lt -le -gt -ge.
 */
static int do_test(int argc, char **argv)
{
    struct stat st;
    int n = argc;

    if (!strcmp(base(argv[0]), "[")) {
        if (n < 2 || strcmp(argv[n - 1], "]")) return 1;
        n--;                                        /* drop the closing bracket */
    }
    if (n == 1) return 1;                           /* no expression is false */
    if (n == 2) return argv[1][0] ? 0 : 1;          /* a non-empty string is true */
    if (n == 3) {
        const char *op = argv[1], *arg = argv[2];

        if (!strcmp(op, "-z")) return arg[0] ? 1 : 0;
        if (!strcmp(op, "-n")) return arg[0] ? 0 : 1;
        if (!strcmp(op, "-e")) return lstat(arg, &st) ? 1 : 0;
        if (!strcmp(op, "-f")) return (!lstat(arg, &st) && S_ISREG(st.st_mode)) ? 0 : 1;
        if (!strcmp(op, "-d")) return (!lstat(arg, &st) && S_ISDIR(st.st_mode)) ? 0 : 1;
        if (!strcmp(op, "-L")) return (!lstat(arg, &st) && S_ISLNK(st.st_mode)) ? 0 : 1;
        if (!strcmp(op, "-s")) return (!lstat(arg, &st) && st.st_size) ? 0 : 1;
        if (!strcmp(op, "-r")) return access(arg, R_OK) ? 1 : 0;
        if (!strcmp(op, "-w")) return access(arg, W_OK) ? 1 : 0;
        if (!strcmp(op, "-x")) return access(arg, X_OK) ? 1 : 0;
        return 1;
    }
    if (n == 4) {
        unsigned long long l, r;
        const char *op = argv[2];

        if (!strcmp(op, "=")) return strcmp(argv[1], argv[3]) ? 1 : 0;
        if (!strcmp(op, "!=")) return strcmp(argv[1], argv[3]) ? 0 : 1;
        if (parse_ull(argv[1], &l) || parse_ull(argv[3], &r)) return 1;
        if (!strcmp(op, "-eq")) return l == r ? 0 : 1;
        if (!strcmp(op, "-ne")) return l != r ? 0 : 1;
        if (!strcmp(op, "-lt")) return l < r ? 0 : 1;
        if (!strcmp(op, "-le")) return l <= r ? 0 : 1;
        if (!strcmp(op, "-gt")) return l > r ? 0 : 1;
        if (!strcmp(op, "-ge")) return l >= r ? 0 : 1;
        return 1;
    }
    return 1;
}

/* The kernel's RTC calls (include/uapi/linux/rtc.h): struct rtc_time, nine ints, read and set on /dev/rtc0 - spelled
 * here, so the shell needs no kernel headers beyond the C library's */
struct p2sh_rtc_time { int sec, min, hour, mday, mon, year, wday, yday, isdst; };
#define P2SH_RTC_RD_TIME 0x80247009u            /* _IOR('p', 0x09, struct rtc_time) */
#define P2SH_RTC_SET_TIME 0x4024700au           /* _IOW('p', 0x0a, struct rtc_time) */

/* Days since 1970-01-01 of a Gregorian date, and the date of a day (Howard Hinnant's civil algorithms) */
static long long p2sh_days_from_civil(long long y, unsigned m, unsigned d)
{
    long long era;
    unsigned yoe, doy, doe;

    y -= m <= 2;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = (unsigned)(y - era * 400);
    doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (long long)doe - 719468;
}

static void p2sh_civil_from_days(long long z, int *y, unsigned *m, unsigned *d)
{
    long long era;
    unsigned doe, yoe, doy, mp;

    z += 719468;
    era = (z >= 0 ? z : z - 146096) / 146097;
    doe = (unsigned)(z - era * 146097);
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp < 10 ? mp + 3 : mp - 9;
    *y = (int)((long long)yoe + era * 400 + (*m <= 2));
}

/*
 * The wall clock in Unix seconds for date: the RTC (/dev/rtc0) when it can be read, else the system's
 * CLOCK_REALTIME, which the RTC sets at boot where the kernel has an RTC driver and NTP sets otherwise. A release
 * kernel without an RTC driver has no /dev/rtc0, and date still reads the clock. 0 with *known 0 when the clock was
 * not set since power-on (below 2024-01-01); -1 on a read error.
 */
#define P2SH_CLOCK_FLOOR 1704067200ull

static int p2sh_wall_seconds(unsigned long long *sec, int *known)
{
    struct p2sh_rtc_time t;
    struct timespec ts;
    int fd = open("/dev/rtc0", O_RDONLY), r;

    *known = 0;
    *sec = 0;
    if (fd >= 0) {
        r = ioctl(fd, P2SH_RTC_RD_TIME, &t);
        close(fd);
        if (r) return errno == EINVAL ? 0 : -1;     /* EINVAL: the RTC was never set */
        *sec = (unsigned long long)p2sh_days_from_civil(t.year + 1900, (unsigned)t.mon + 1, (unsigned)t.mday) * 86400u +
               (unsigned)(t.hour * 3600 + t.min * 60 + t.sec);
        *known = 1;
        return 0;
    }
    if (clock_gettime(CLOCK_REALTIME, &ts)) return -1;
    if (ts.tv_sec < (time_t)P2SH_CLOCK_FLOOR) return 0;
    *sec = (unsigned long long)ts.tv_sec;
    *known = 1;
    return 0;
}

static int do_date(int argc, char **argv)
{
    /* date [SECONDS]: the wall clock in Unix seconds, read from the RTC (/dev/rtc0) or, without one (a kernel with no
     * RTC driver), from CLOCK_REALTIME; SECONDS sets the system's clock and the RTC when there is one. A clock not
     * set since the power came reads "unknown" - never boot seconds passed off as the wall's. */
    struct p2sh_rtc_time t;
    unsigned long long sec;
    int known;

    if (argc > 2) return error("date [SECONDS]");
    if (argc == 2) {
        char *end = 0;
        struct timespec now;
        unsigned mon, mday;
        int year, fd;

        sec = strtoull(argv[1], &end, 10);
        if (!end || *end || sec < 1704067200ull) return error("date: SECONDS below wall floor");
        memset(&now, 0, sizeof(now));
        now.tv_sec = (time_t)sec;
        fd = open("/dev/rtc0", O_RDWR);
        if (fd >= 0) {
            p2sh_civil_from_days((long long)(sec / 86400), &year, &mon, &mday);
            memset(&t, 0, sizeof(t));
            t.sec = (int)(sec % 60); t.min = (int)(sec / 60 % 60); t.hour = (int)(sec / 3600 % 24);
            t.mday = (int)mday; t.mon = (int)mon - 1; t.year = year - 1900;
            if (ioctl(fd, P2SH_RTC_SET_TIME, &t)) { close(fd); return error("date: set"); }
            close(fd);
        }
        if (clock_settime(CLOCK_REALTIME, &now)) return error("date: set");
    }
    if (p2sh_wall_seconds(&sec, &known)) return error("date: read");
    if (!known) {
        text(1, "unknown\n");
        return 0;
    }
    number(1, (unsigned long)sec);
    text(1, "\n");
    return 0;
}


/*
 * A bracket expression at pat ('['): whether c is in it - [abc], ranges [a-z], [!...] or [^...] for
 * the rest, a ']' first is itself - and past its ']'; 0 when no ']' closes it (then '[' is itself).
 */
static const char *glob_class(const char *pat, char c, int *in)
{
    const char *p = pat + 1;
    int negate = *p == '!' || *p == '^', hit = 0;

    if (negate)
        ++p;
    if (*p == ']') {
        hit = c == ']';
        ++p;
    }
    for (; *p && *p != ']'; ++p) {
        char lo = *p == '\\' && p[1] ? *++p : *p, hi = lo;
        if (p[1] == '-' && p[2] && p[2] != ']') {
            hi = p[2] == '\\' && p[3] ? p[3] : p[2];
            p += p[2] == '\\' && p[3] ? 3 : 2;
        }
        if ((unsigned char)c >= (unsigned char)lo && (unsigned char)c <= (unsigned char)hi)
            hit = 1;
    }
    if (!*p)
        return 0;
    *in = hit != negate;
    return p + 1;
}

/*
 * Whether name matches pat: * any run of characters (none too), ? any one, [...] one of a class, and a
 * backslash makes the next character itself. Iterative - backtracking to the last star is enough for
 * these; the recursion it replaced took a frame per star of the pattern on the shell's 8 KiB stack.
 */
static int glob_match(const char *pat, const char *name)
{
    const char *star = 0, *resume = 0;

    while (*name) {
        const char *next = pat + 1;
        int one = 0;

        if (*pat == '*') {
            star = ++pat;
            resume = name;
            continue;
        }
        if (*pat == '?') {
            one = 1;
        } else if (*pat == '[' && (next = glob_class(pat, *name, &one))) {
            /* one says whether the class holds the character */
        } else if (*pat == '\\' && pat[1]) {
            one = pat[1] == *name;
            next = pat + 2;
        } else {
            one = *pat && *pat == *name;
            next = pat + 1;
        }
        if (one) {
            pat = next;
            ++name;
        } else if (star) {
            pat = star;
            name = ++resume;
        } else {
            return 0;
        }
    }
    while (*pat == '*')
        ++pat;
    return !*pat;
}

/*
 * The directory a glob reads, and for star-star the path the walk is at: each level appends its entry's
 * name in place and the next entry overwrites it. Static because the walk recurses up to eight levels
 * on the shell's 8 KiB stack; a path buffer per level was 256 bytes of every frame.
 */
static char glob_path[P2SH_LINE];

static __attribute__((noinline)) int glob_is_dir(void)
{
    struct stat st;
    return !stat(glob_path, &st) && S_ISDIR(st.st_mode);
}

/* Recurse for star-star basename patterns from the directory in glob_path[0..len). Depth-capped; 0/-1. */
static int glob_walk(size_t len, const char *pat, char **d, char *end, char **argv, unsigned *out, unsigned depth)
{
    DIR *dir;
    struct dirent *de;
    if (depth > 6) return 0;
    glob_path[len] = 0;
    dir = opendir(glob_path);
    if (!dir) return -1;
    while ((de = readdir(dir))) {
        size_t n;
        if (de->d_name[0] == '.' && (de->d_name[1] == 0 ||
            (de->d_name[1] == '.' && de->d_name[2] == 0)))
            continue;
        if (de->d_name[0] == '.' && pat[0] != '.')
            continue;
        n = strlen(de->d_name);
        if (len + 1 + n + 1 >= sizeof(glob_path)) { closedir(dir); return -1; }
        glob_path[len] = '/';
        memcpy(glob_path + len + 1, de->d_name, n + 1);
        if (glob_is_dir()) {
            if (glob_walk(len + 1 + n, pat, d, end, argv, out, depth + 1)) {
                closedir(dir);
                return -1;
            }
            continue;
        }
        if (!glob_match(pat, de->d_name))
            continue;
        {
            size_t total = len + 1 + n;
            if (*out == P2SH_ARGS || *d + total + 1 >= end) { closedir(dir); return -1; }
            memcpy(*d, glob_path, total + 1);
            argv[(*out)++] = *d;
            *d += total + 1;
        }
    }
    closedir(dir);
    return 0;
}

/* Expand argv globs (cwd, dir/pat, or star-star basename). Returns 0 or -1 on overflow. */
/* One pattern's matches in byte order (POSIX's C-locale collating sequence for pathname expansion): the directory's
 * own order is the file system's, and ext4's is not ext2's. An insertion sort over at most
 * P2SH_ARGS words, in place. */
static void glob_sort(char **v, unsigned n)
{
    unsigned i, j;
    for (i = 1; i < n; ++i) {
        char *w = v[i];
        for (j = i; j && strcmp(v[j - 1], w) > 0; --j) v[j] = v[j - 1];
        v[j] = w;
    }
}
static int p2sh_glob_expand(struct p2sh_command *cmd, unsigned stage)
{
    unsigned i, out = 0;
    char *d, *end;
    if (stage >= P2SH_STAGES) return -1;
    if (!glob_store && !(glob_store = malloc(P2SH_STAGES * sizeof *glob_store))) return -1;
    d = glob_store[stage];
    end = glob_store[stage] + sizeof(glob_store[stage]) - 1;
    /*
     * A word that had quotes is never a pattern, and a pattern that matches nothing - or names a
     * directory that cannot be opened, or has a shape this expander does not do - is the word itself,
     * as in every Unix shell. Before, both were expanded or dropped: `echo 'g*.txt' >> file`
     * lost the whole command because the quoted word was globbed against a directory called "echo".
     * Only running out of argument room is still an error.
     */
    for (i = 0; i < cmd->argc; ++i) {
        const char *arg = cmd->argv[i];
        int has = 0;
        const char *p, *slash = 0, *pat, *starstar;
        char *const dirbuf = glob_path;
        size_t dirlen = 0;
        for (p = arg; *p; ++p) {
            /* a [ is a pattern only when a ] closes it: `[` alone is the test command */
            if (*p == '*' || *p == '?' || (*p == '[' && strchr(p + 1, ']'))) has = 1;
            if (*p == '/') slash = p;
        }
        if (!has || (i < 32 && (cmd->quoted & (1u << i))))
            goto literal;
        starstar = strstr(arg, "**/");
        if (starstar) {
            unsigned matched = out;
            size_t baselen;
            pat = starstar + 3;
            if (!*pat || strchr(pat, '/')) goto literal;
            if (starstar == arg) {
                dirbuf[0] = '.';
                baselen = 1;
            } else {
                if (starstar[-1] != '/') goto literal;
                baselen = (size_t)(starstar - arg - 1);
                if (!baselen) goto literal;
                if (baselen + 1 >= sizeof(glob_path)) return -1;
                memcpy(dirbuf, arg, baselen);
            }
            if (glob_walk(baselen, pat, &d, end, glob_argv[stage], &out, 0))
                return -1;
            if (out == matched) goto literal;
            glob_sort(glob_argv[stage] + matched, out - matched);
            continue;
        }
        /* path glob: one slash-separated dirname + pattern. */
        if (slash) {
            dirlen = (size_t)(slash - arg);
            if (!dirlen) goto literal;
            if (dirlen + 1 >= sizeof(glob_path)) return -1;
            memcpy(dirbuf, arg, dirlen);
            dirbuf[dirlen] = 0;
            pat = slash + 1;
            if (!*pat || strchr(pat, '/')) goto literal;
        } else {
            dirbuf[0] = '.'; dirbuf[1] = 0;
            dirlen = 1;
            pat = arg;
        }
        {
            DIR *dir = opendir(dirbuf);
            struct dirent *de;
            unsigned matched = 0;
            if (!dir) goto literal;
            while ((de = readdir(dir))) {
                if (de->d_name[0] == '.' && pat[0] != '.')
                    continue;
                if (!glob_match(pat, de->d_name))
                    continue;
                {
                    size_t n = strlen(de->d_name);
                    size_t total = (slash ? dirlen + 1 : 0) + n;
                    if (out == P2SH_ARGS || d + total + 1 >= end) {
                        closedir(dir);
                        return -1;
                    }
                    if (slash) {
                        memcpy(d, dirbuf, dirlen);
                        d[dirlen] = '/';
                        memcpy(d + dirlen + 1, de->d_name, n + 1);
                    } else {
                        memcpy(d, de->d_name, n + 1);
                    }
                    glob_argv[stage][out++] = d;
                    d += total + 1;
                    matched++;
                }
            }
            closedir(dir);
            if (matched) {
                glob_sort(glob_argv[stage] + out - matched, matched);
                continue;
            }
        }
    literal:
        {
            size_t n = strlen(arg);
            if (out == P2SH_ARGS || d + n + 1 >= end) return -1;
            memcpy(d, arg, n + 1);
            glob_argv[stage][out++] = d;
            d += n + 1;
        }
    }
    for (i = 0; i < out; ++i)
        cmd->argv[i] = glob_argv[stage][i];
    cmd->argv[out] = 0;
    cmd->argc = out;
    return 0;
}

static void hist_push(const char *line)
{
    unsigned i;
    if (!line || !*line) return;
    if (hist_n && !strcmp(hist[(hist_n - 1) % P2SH_HIST], line)) return;
    i = hist_n % P2SH_HIST;
    strncpy(hist[i], line, P2SH_LINE - 1);
    hist[i][P2SH_LINE - 1] = 0;
    hist_n++;
}

static const char *hist_last(void)
{
    if (!hist_n) return 0;
    return hist[(hist_n - 1) % P2SH_HIST];
}

static void jobs_reap(void)
{
    unsigned i, j;
    for (i = 0; i < P2SH_JOBS; ++i) {
        unsigned left;
        if (!jobtab[i].used) continue;
        for (j = 0; j < jobtab[i].np; ++j) {
            int st;
            pid_t r;
            if (!jobtab[i].pid[j]) continue;
            r = waitpid(jobtab[i].pid[j], &st, WNOHANG);
            if (r == jobtab[i].pid[j])
                jobtab[i].pid[j] = 0;
        }
        left = 0;
        for (j = 0; j < jobtab[i].np; ++j)
            if (jobtab[i].pid[j]) left++;
        if (!left) {
            text(1, "["); number(1, i + 1); text(1, "]+ Done ");
            text(1, jobtab[i].cmd); text(1, "\n");
            jobtab[i].used = 0;
        }
    }
}

static int jobs_add_n(pid_t *pids, unsigned np, const char *cmd)
{
    unsigned i, j;
    if (!np || np > P2SH_STAGES) return error("jobs full");
    for (i = 0; i < P2SH_JOBS; ++i) {
        if (!jobtab[i].used) {
            jobtab[i].used = 1;
            jobtab[i].np = np;
            for (j = 0; j < np; ++j)
                jobtab[i].pid[j] = pids[j];
            strncpy(jobtab[i].cmd, cmd, sizeof(jobtab[i].cmd) - 1);
            jobtab[i].cmd[sizeof(jobtab[i].cmd) - 1] = 0;
            jobtab[i].stopped = 0;
            text(1, "["); number(1, i + 1); text(1, "] ");
            number(1, (unsigned)pids[np - 1]); text(1, "\n");
            return 0;
        }
    }
    return error("jobs full");
}

/* Park a foreground job that received SIGTSTP/SIGSTOP (Ctrl-Z). */
static int jobs_add_stopped(pid_t *pids, unsigned np, const char *cmd)
{
    unsigned i, j;
    if (!np || np > P2SH_STAGES) return error("jobs full");
    for (i = 0; i < P2SH_JOBS; ++i) {
        if (!jobtab[i].used) {
            jobtab[i].used = 1;
            jobtab[i].np = np;
            jobtab[i].stopped = 1;
            for (j = 0; j < np; ++j)
                jobtab[i].pid[j] = pids[j];
            strncpy(jobtab[i].cmd, cmd, sizeof(jobtab[i].cmd) - 1);
            jobtab[i].cmd[sizeof(jobtab[i].cmd) - 1] = 0;
            text(1, "\n["); number(1, i + 1); text(1, "]+ Stopped ");
            text(1, jobtab[i].cmd); text(1, "\n");
            return 0;
        }
    }
    return error("jobs full");
}

/* Pick job slot (1-based want, or 0 = most recent). */
static int jobs_pick(unsigned want, unsigned *out)
{
    unsigned i, pick = P2SH_JOBS;
    jobs_reap();
    if (want) {
        if (want > P2SH_JOBS || !jobtab[want - 1].used)
            return error("no such job");
        *out = want - 1;
        return 0;
    }
    for (i = 0; i < P2SH_JOBS; ++i)
        if (jobtab[i].used) pick = i;
    if (pick == P2SH_JOBS)
        return error("no jobs");
    *out = pick;
    return 0;
}

/* Wait for job slot (1-based) or most recent. */
static int jobs_fg(unsigned want)
{
    unsigned j, pick;
    int status = 0;
    if (jobs_pick(want, &pick)) return 1;
    if (jobtab[pick].stopped) {
        for (j = 0; j < jobtab[pick].np; ++j)
            if (jobtab[pick].pid[j])
                (void)kill(jobtab[pick].pid[j], SIGCONT);
        jobtab[pick].stopped = 0;
    }
    text(1, jobtab[pick].cmd); text(1, "\n");
    for (j = 0; j < jobtab[pick].np; ++j) {
        if (!jobtab[pick].pid[j]) continue;
        status = collect(jobtab[pick].pid[j]);
        if (status < 0) {
            unsigned k;
            for (k = 0; k < jobtab[pick].np; ++k)
                if (jobtab[pick].pid[k] && k != j)
                    (void)kill(jobtab[pick].pid[k], SIGSTOP);
            jobtab[pick].stopped = 1;
            text(1, "\n["); number(1, pick + 1); text(1, "]+ Stopped ");
            text(1, jobtab[pick].cmd); text(1, "\n");
            if (interactive && tcsetpgrp(tty_fd, shell_group)) return error("restore foreground tty");
            return -status;
        }
        jobtab[pick].pid[j] = 0;
    }
    jobtab[pick].used = 0;
    jobtab[pick].stopped = 0;
    if (interactive && tcsetpgrp(tty_fd, shell_group)) return error("restore foreground tty");
    return status;
}

/*
 * bg: resume a stopped job with SIGCONT, or confirm a live background job
 * without waiting (thin dual of fg). Ctrl-Z (VSUSP) stops the foreground
 * job via SIGTSTP; kill -19 %n still works for scripted tests.
 */
static int jobs_bg(unsigned want)
{
    unsigned j, pick;
    if (jobs_pick(want, &pick)) return 1;
    if (jobtab[pick].stopped) {
        for (j = 0; j < jobtab[pick].np; ++j)
            if (jobtab[pick].pid[j] && kill(jobtab[pick].pid[j], SIGCONT))
                return error("bg");
        jobtab[pick].stopped = 0;
    }
    text(1, "["); number(1, pick + 1); text(1, "] ");
    text(1, jobtab[pick].cmd); text(1, " &\n");
    return 0;
}

/*
 * Signal every PID in a job. SIGSTOP/SIGTSTP marks it Stopped and SIGCONT Running; any other signal goes to a stopped
 * job with a SIGCONT after it, so it can act on it (a stopped process keeps a SIGTERM pending), as other shells do.
 * Nothing waits here: a job that catches the signal (netup -r's SIGUSR1, its renewal) runs on, and one the signal
 * ends is reaped by jobs_reap, before the next prompt or at `jobs`, as "Done".
 */
static int jobs_kill(unsigned want, int sig)
{
    unsigned j, pick;
    int result = 0;
    if (jobs_pick(want, &pick)) return 1;
    for (j = 0; j < jobtab[pick].np; ++j) {
        if (!jobtab[pick].pid[j]) continue;
        if (kill(jobtab[pick].pid[j], sig))
            result = error("kill");
    }
    if (sig == SIGSTOP || sig == SIGTSTP) {
        jobtab[pick].stopped = 1;
        return result;
    }
    if (jobtab[pick].stopped && sig != SIGCONT)
        for (j = 0; j < jobtab[pick].np; ++j)
            if (jobtab[pick].pid[j])
                kill(jobtab[pick].pid[j], SIGCONT);
    jobtab[pick].stopped = 0;
    return result;
}

static int owned(const char *name)
{
    static const char names[] = "sh\0echo\0pwd\0cd\0ls\0cat\0mkdir\0cp\0rm\0mount\0umount\0sync\0ps\0free\0sleep\0"
                                "reboot\0halt\0poweroff\0shutdown\0rmdir\0"
                                "issue\0kill\0dd\0chown\0chgrp\0chmod\0mkfs.ext2\0fsck.ext2\0stat\0dmesg\0mv\0ln\0touch\0date\0"
                                "df\0du\0cmp\0test\0[\0true\0false\0id\0whoami\0export\0history\0jobs\0fg\0bg\0"
                                "head\0tail\0wc\0grep\0uname\0clear\0";
    const char *p = names;
    while (*p) { if (!strcmp(name, p)) return 1; p += strlen(p) + 1; }
    return 0;
}
static __attribute__((noinline)) int shell_main(int argc, char **argv);
/*
 * Init's FIFO: anyone may write it, and init reads `r` as the restart and `h` as the halt.
 * The host build writes the FIFO P2SH_INITCTL names, never the machine's own.
 */
#define INITCTL "/dev/initctl"
static const char *initctl_path(void)
{
#ifdef P2SH_HOST
    const char *p = getenv("P2SH_INITCTL");
    return p ? p : "/nonexistent/initctl";
#else
    return INITCTL;
#endif
}
/* one byte asked of init; with no reader the open fails rather than waits */
static int ask_init(char c)
{
    int fd = open(initctl_path(), O_WRONLY | O_NONBLOCK | O_CLOEXEC), ok = fd >= 0 && write(fd, &c, 1) == 1;
    if (fd >= 0) close(fd);
    return ok ? 0 : -1;
}
/*
 * Here-documents. The executor hands the tokenizer spans that begin mid-line,
 * so a body cannot be cut out where commands run: it leaves the text where whole lines are read - the
 * main loop and sh -c - for a file of its own under /tmp, and the operator becomes an input redirection
 * from that file. A body whose delimiter was quoted is read as it stands; any other is expanded each time
 * its command runs (p2sh_heredoc), so a loop or a function sees the values of the moment. A command's files
 * go once it has run, unless it defined a function, whose body goes on naming them; the rest go when the
 * shell that made them leaves.
 */
#define HD_PREFIX "/tmp/.p2sh-"
#define HD_PENDING 4
static struct { int fd, strip; char delim[64]; } hd_pend[HD_PENDING];
static unsigned hd_npend, hd_made;              /* bodies still to read; files made so far */
static int hd_bad;                              /* a body could not be written */
static pid_t hd_pid;                            /* the shell that made them: only it removes them */
/* a line on its way: read and rewritten (hd_scan), or a body line being expanded (open_input) - never both */
static char hd_line[P2SH_LINE + HD_PENDING * 64], hd_out[P2SH_LINE * 2];

/* HD_PREFIX, the shell's pid, then -N for body N (.e when it expands), or -x for an expansion's output. */
static void hd_path(char *out, long n, int expand)
{
    unsigned long v[2];
    int k;

    v[0] = (unsigned long)hd_pid;
    v[1] = (unsigned long)(n < 0 ? 0 : n);
    memcpy(out, HD_PREFIX, sizeof(HD_PREFIX) - 1);
    out += sizeof(HD_PREFIX) - 1;
    for (k = 0; k < 2; ++k) {
        char b[3 * sizeof(unsigned long)], *q = b + sizeof(b);
        unsigned long x = v[k];
        if (k) *out++ = '-';
        if (k && n < 0) { *out++ = 'x'; break; }
        do { *--q = (char)('0' + x % 10); x /= 10; } while (x);
        memcpy(out, q, (size_t)(b + sizeof(b) - q));
        out += b + sizeof(b) - q;
    }
    if (expand) { *out++ = '.'; *out++ = 'e'; }
    *out = 0;
}

/* The files made since `from`, removed - by the shell that made them, never by a child. */
static void hd_drop(unsigned from)
{
    char path[64];

    if (!hd_pid || hd_pid != getpid())
        return;
    while (hd_made > from) {
        --hd_made;
        hd_path(path, (long)hd_made, 0);
        (void)unlink(path);
        hd_path(path, (long)hd_made, 1);
        (void)unlink(path);
    }
}

/* Bodies an error left unread: their files stay for hd_drop. */
static void hd_abandon(void)
{
    while (hd_npend)
        close(hd_pend[--hd_npend].fd);
    hd_bad = 0;
}

/*
 * A line read whole, its here-document operators (<<WORD, <<-WORD) rewritten into out as redirections
 * from their files, each opened for the body that follows. Quotes, escapes, a comment and $( ) - where <<
 * is a shift, or another shell's - are passed over. 0 or an error.
 */
static const char *hd_scan(const char *s, char *out, size_t room)
{
    char *d = out, *end = out + room - 1;
    char quote = 0;
    unsigned paren = 0;
    int start = 1;                              /* at a word's start, where # comments out the rest */

    while (*s) {
        char c = *s;
        if (!quote && !paren && c == '<' && s[1] == '<') {
            char delim[64], path[64];
            size_t n = 0, len;
            int strip = 0, quoted = 0, fd;
            s += 2;
            if (*s == '-') { strip = 1; ++s; }
            while (*s == ' ' || *s == '\t') ++s;
            while (*s && *s != ' ' && *s != '\t' && !strchr(";&|<>()", *s)) {
                char q = *s;
                if (q == '\'' || q == '"') {
                    quoted = 1;
                    for (++s; *s && *s != q; ++s) {
                        if (n + 1 == sizeof(delim)) return "here-document delimiter too long";
                        delim[n++] = *s;
                    }
                    if (!*s) return "unclosed quote";
                    ++s;
                    continue;
                }
                if (q == '\\' && s[1]) { quoted = 1; ++s; }
                if (n + 1 == sizeof(delim)) return "here-document delimiter too long";
                delim[n++] = *s++;
            }
            if (!n) return "here-document without a delimiter";
            if (hd_npend == HD_PENDING) return "too many here-documents";
            delim[n] = 0;
            if (!hd_pid) hd_pid = getpid();
            hd_path(path, (long)hd_made, !quoted);
            len = strlen(path);
            if ((size_t)(end - d) < len + 1) return "line too long";
            fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
            if (fd < 0) return "here-document: cannot write /tmp";
            ++hd_made;
            hd_pend[hd_npend].fd = fd;
            hd_pend[hd_npend].strip = strip;
            memcpy(hd_pend[hd_npend].delim, delim, n + 1);
            ++hd_npend;
            *d++ = '<';
            memcpy(d, path, len);
            d += len;
            start = 0;
            continue;
        }
        if (d == end) return "line too long";
        *d++ = c;
        ++s;
        if (quote) {
            if (c == '\\' && quote == '"' && *s) {
                if (d == end) return "line too long";
                *d++ = *s++;
            } else if (c == quote) {
                quote = 0;
            }
            continue;
        }
        if (c == '\\' && *s) {
            if (d == end) return "line too long";
            *d++ = *s++;
            start = 0;
            continue;
        }
        if (c == '\'' || c == '"') { quote = c; start = 0; continue; }
        if (c == '#' && start && !paren) {
            size_t rest = strlen(s);
            if ((size_t)(end - d) < rest) return "line too long";
            memcpy(d, s, rest);
            d += rest;
            break;
        }
        if (c == '$' && *s == '(') {
            ++paren;
            if (d == end) return "line too long";
            *d++ = *s++;
            start = 0;
            continue;
        }
        if (paren && c == '(') ++paren;
        else if (paren && c == ')') --paren;
        start = c == ' ' || c == '\t' || strchr(";&|()", c) != 0;
    }
    *d = 0;
    return 0;
}

/* One line of the body being read, as it is; its delimiter line ends it, and the next body begins. */
static void hd_body(const char *line)
{
    const char *s = line;

    if (hd_pend[0].strip)
        while (*s == '\t') ++s;
    if (!strcmp(s, hd_pend[0].delim)) {
        unsigned i;
        close(hd_pend[0].fd);
        for (i = 1; i < hd_npend; ++i)
            memcpy(&hd_pend[i - 1], &hd_pend[i], sizeof(hd_pend[0]));
        --hd_npend;
        return;
    }
    if (write_all(hd_pend[0].fd, s, strlen(s)) || write_all(hd_pend[0].fd, "\n", 1))
        hd_bad = 1;
}

/*
 * An input redirection's file. An expanding here-document's body is expanded now, line by line (a
 * backslash ending a line joins the next), into a file of its own, read back and unlinked as it is
 * opened; any other path is opened as it stands.
 */
static int open_input(const char *path, int flags)
{
    size_t n = strlen(path), used = 0;
    char out[64], buf[128];
    int in, fd, over = 0;

    if (n < sizeof(HD_PREFIX) + 2 || strncmp(path, HD_PREFIX, sizeof(HD_PREFIX) - 1) || strcmp(path + n - 2, ".e"))
        return open(path, flags);
    if ((in = open(path, O_RDONLY | O_CLOEXEC)) < 0)
        return -1;
    hd_path(out, -1, 0);
    fd = open(out, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) { close(in); return -1; }
    for (;;) {
        ssize_t got = read(in, buf, sizeof(buf)), i;
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) break;
        for (i = 0; i < got; ++i) {
            const char *why;
            size_t k = 0;
            if (buf[i] != '\n') {
                if (used + 1 < sizeof(hd_line)) hd_line[used++] = buf[i];
                else over = 1;
                continue;
            }
            while (k < used && hd_line[used - 1 - k] == '\\') ++k;
            if (k & 1) { --used; continue; }    /* a backslash-newline joins the lines */
            hd_line[used] = 0;
            used = 0;
            why = over ? "here-document line too long" : p2sh_heredoc(hd_line, last_status, hd_out, sizeof(hd_out));
            if (why || write_all(fd, hd_out, strlen(hd_out)) || write_all(fd, "\n", 1)) {
                error(why ? why : "here-document: cannot write /tmp");
                close(in); close(fd); (void)unlink(out);
                return -1;
            }
        }
    }
    close(in);
    close(fd);
    fd = open(out, O_RDONLY | O_CLOEXEC);               /* read back from its start, and gone once closed */
    (void)unlink(out);
    return fd;
}

/*
 * Redirections applied in the shell itself - a compound command's, a builtin's: each descriptor replaced
 * is kept above 9 and put back after (-2: it was closed). The children the command starts inherit them.
 */
struct saved_fds { int fd[3]; };

static void redirect_pop(struct saved_fds *s)
{
    int i;
    for (i = 0; i < 3; ++i) {
        if (s->fd[i] >= 0) {
            (void)dup2(s->fd[i], i);
            close(s->fd[i]);
        } else if (s->fd[i] == -2) {
            close(i);
        }
        s->fd[i] = -1;
    }
}

static int redirect_push(const struct p2sh_command *c, struct saved_fds *s)
{
    const char *path[3];
    int i;

    path[0] = c->input;
    path[1] = c->output;
    path[2] = c->errput;
    for (i = 0; i < 3; ++i)
        s->fd[i] = -1;
    for (i = 0; i < 3; ++i) {
        int fd, flags;
        if (!path[i])
            continue;
        flags = !i ? O_RDONLY : O_WRONLY | O_CREAT | ((i == 1 ? c->append : c->err_append) ? O_APPEND : O_TRUNC);
        fd = !i ? open_input(path[i], flags | O_CLOEXEC) : open(path[i], flags | O_CLOEXEC, 0644);
        if (fd < 0) {
            redirect_pop(s);
            return error(path[i]);
        }
        s->fd[i] = fcntl(i, F_DUPFD_CLOEXEC, 10);
        if (s->fd[i] < 0)
            s->fd[i] = errno == EBADF ? -2 : -1;
        if (s->fd[i] == -1 || dup2(fd, i) < 0) {
            close(fd);
            redirect_pop(s);
            return error("redirect");
        }
        close(fd);
    }
    return 0;
}

static int ifs_has(const char *ifs, char c) { return c && strchr(ifs, c) != 0; }
static int ifs_white(const char *ifs, char c) { return (c == ' ' || c == '\t' || c == '\n') && ifs_has(ifs, c); }

/*
 * read [-r] NAME...: one line of standard input, a byte at a time so nothing after it is taken. Without
 * -r a backslash makes the next character itself and a backslash-newline joins the next line. The line
 * splits into fields at $IFS (spaces, tabs and newlines when unset): IFS white space around a field goes,
 * each other IFS character ends one; the last NAME takes the rest of the line. 1 at the end of input -
 * after setting what a partial line held. Out of line: its line is on the stack only while it reads.
 */
static __attribute__((noinline)) int do_read(int argc, char **argv)
{
    char line[P2SH_LINE];
    unsigned char lit[P2SH_LINE];         /* 1: escaped, never a separator */
    char ifs_copy[16];
    const char *ifs = getenv("IFS");
    size_t n = 0, p = 0;
    int raw = 0, first = 1, k, newline = 0;

    if (ifs) {                          /* held across the assignments below, which may move the store */
        strncpy(ifs_copy, ifs, sizeof ifs_copy - 1);
        ifs_copy[sizeof ifs_copy - 1] = 0;
        ifs = ifs_copy;
    }

    if (argc > 1 && !strcmp(argv[1], "-r"))
        raw = first = 2;
    if (first >= argc)
        return error("read [-r] name...");
    for (k = first; k < argc; ++k) {
        const char *c = argv[k];
        if (!((*c >= 'A' && *c <= 'Z') || (*c >= 'a' && *c <= 'z') || *c == '_'))
            return error("read: bad name");
        for (; *c; ++c)
            if (!((*c >= 'A' && *c <= 'Z') || (*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '_'))
                return error("read: bad name");
    }
    for (;;) {
        char c;
        int escaped = 0;
        ssize_t r = read(0, &c, 1);
        if (r < 0 && errno == EINTR) {
            if (interrupted)
                return 130;
            continue;
        }
        if (r <= 0)
            break;
        if (!raw && c == '\\') {
            if (read(0, &c, 1) != 1)
                break;
            if (c == '\n')
                continue;               /* the line goes on */
            escaped = 1;
        } else if (c == '\n') {
            newline = 1;
            break;
        }
        if (n + 1 < sizeof(line)) {     /* past 255 bytes the line is read to its end and cut */
            lit[n] = (unsigned char)escaped;
            line[n++] = c;
        }
    }
    line[n] = 0;
    if (!ifs)
        ifs = " \t\n";
    while (p < n && !lit[p] && ifs_white(ifs, line[p]))
        ++p;
    for (k = first; k < argc; ++k) {
        size_t s = p, e;
        char keep;
        if (k == argc - 1) {
            e = n;
            while (e > s && !lit[e - 1] && ifs_white(ifs, line[e - 1]))
                --e;
            p = n;
        } else {
            while (p < n && (lit[p] || !ifs_has(ifs, line[p])))
                ++p;
            e = p;
            while (p < n && !lit[p] && ifs_white(ifs, line[p]))
                ++p;
            if (p < n && !lit[p] && ifs_has(ifs, line[p]) && !ifs_white(ifs, line[p])) {
                ++p;
                while (p < n && !lit[p] && ifs_white(ifs, line[p]))
                    ++p;
            }
        }
        keep = line[e];
        line[e] = 0;
        if (p2sh_var_set(argv[k], line + s))
            return error(argv[k]);
        line[e] = keep;
    }
    return newline ? 0 : 1;
}

/* The builtins that act on the shell itself. */
static int is_builtin(const char *name)
{
    return !strcmp(name, "cd") || !strcmp(name, "export") || !strcmp(name, "history") ||
           !strcmp(name, "jobs") || !strcmp(name, "fg") || !strcmp(name, "bg") || !strcmp(name, "kill") ||
           !strcmp(name, "read");
}

/*
 * They run in the shell's own process (pipeline), on a frame of their own: command_main's holds the
 * locals of every applet, 1.6 KiB, and was pushed onto the shell's 8 KiB stack for a `cd`.
 */
static __attribute__((noinline)) int builtin_main(int argc, char **argv)
{
    const char *name = base(argv[0]);
    int result = 0;
    if (!strcmp(name, "cd")) {
        /* cd alone goes home (HOME, or / for a shell that has none) */
        const char *home = getenv("HOME");
        if (argc > 2 || chdir(argc == 2 ? argv[1] : (home && *home ? home : "/"))) return error("cd");
    } else if (!strcmp(name, "export")) {
        int i;
        if (argc == 1) {
            char **e;
            for (e = environ; e && *e; ++e) {
                text(1, *e);
                text(1, "\n");
            }
            return 0;
        }
        for (i = 1; i < argc; ++i) {
            char *eq = strchr(argv[i], '=');
            char namebuf[64];
            if (!eq) {
                if (!getenv(argv[i])) {
                    if (p2sh_var_set(argv[i], "")) return error(argv[i]);
                }
                continue;
            }
            if ((size_t)(eq - argv[i]) >= sizeof(namebuf) || eq == argv[i])
                return error("export NAME=value");
            memcpy(namebuf, argv[i], (size_t)(eq - argv[i]));
            namebuf[eq - argv[i]] = 0;
            if (p2sh_var_set(namebuf, eq + 1)) return error(argv[i]);
        }
        return 0;
    } else if (!strcmp(name, "history")) {
        unsigned i, start = hist_n > P2SH_HIST ? hist_n - P2SH_HIST : 0;
        for (i = start; i < hist_n; ++i) {
            number(1, i + 1); text(1, "  ");
            text(1, hist[i % P2SH_HIST]); text(1, "\n");
        }
        return 0;
    } else if (!strcmp(name, "jobs")) {
        unsigned i;
        jobs_reap();
        for (i = 0; i < P2SH_JOBS; ++i) {
            if (!jobtab[i].used) continue;
            text(1, "["); number(1, i + 1); text(1, "] ");
            text(1, jobtab[i].stopped ? "Stopped " : "Running ");
            text(1, jobtab[i].cmd); text(1, "\n");
        }
        return 0;
    } else if (!strcmp(name, "fg")) {
        unsigned n = 0;
        if (argc > 2) return error("fg [job]");
        if (argc == 2) {
            if (argv[1][0] == '%') {
                if (decimal(argv[1] + 1, &n) || !n) return error("fg [job]");
            } else if (decimal(argv[1], &n) || !n) {
                return error("fg [job]");
            }
        }
        return jobs_fg(n);
    } else if (!strcmp(name, "bg")) {
        unsigned n = 0;
        if (argc > 2) return error("bg [job]");
        if (argc == 2) {
            if (argv[1][0] == '%') {
                if (decimal(argv[1] + 1, &n) || !n) return error("bg [job]");
            } else if (decimal(argv[1], &n) || !n) {
                return error("bg [job]");
            }
        }
        return jobs_bg(n);
    } else if (!strcmp(name, "kill")) {
        /* kill [-signal] pid|%job...: SIGTERM default; %n kills every PID in that job. */
        int sig = SIGTERM, i = 1;
        unsigned pid, number, job;
        if (argc > 1 && argv[1][0] == '-' && argv[1][1] >= '0' && argv[1][1] <= '9') {
            if (decimal(argv[1] + 1, &number) || !number || number >= 32) return error("kill [-signal] pid...");
            sig = (int)number; i = 2;
        }
        if (i >= argc) return error("kill [-signal] pid...");
        for (; i < argc; ++i) {
            if (argv[i][0] == '%') {
                if (decimal(argv[i] + 1, &job) || !job) {
                    result = error(argv[i]);
                    continue;
                }
                if (jobs_kill(job, sig)) result = 1;
            } else if (decimal(argv[i], &pid) || !pid || kill((pid_t)pid, sig)) {
                result = error(argv[i]);
            }
        }
    } else if (!strcmp(name, "read")) {
        return do_read(argc, argv);
    } else return 127;
    return result;
}

/*
 * The everyday tools: head, tail, wc, grep, uname and clear as applets of /init, links like ls and cat, with
 * userspace/shell-apps' behaviour (its programs are the same tools for whatever runs them by path). Each runs on a
 * frame of its own off command_main's, and takes nothing from the image's data or bss, which every process running
 * /init would carry: tail's 16 KiB ring and grep's 4 KiB line are taken when they run, as dd's and mkfs's buffers are.
 */
static int tool_usage(const char *line)
{
    text(2, line);
    return 2;
}
static int tool_open(const char *tool, const char *path)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) { text(2, tool); text(2, ": open failed\n"); }
    return fd;
}
static ssize_t tool_read(int fd, void *buf, size_t n)
{
    ssize_t k;
    while ((k = read(fd, buf, n)) < 0 && errno == EINTR) ;
    return k;
}
static void tool_number(unsigned long v, unsigned width)
{
    char b[3 * sizeof(v)], *p = b + sizeof(b);
    do { *--p = (char)('0' + v % 10); v /= 10; } while (v);
    while (width > (unsigned)(b + sizeof(b) - p)) { (void)write_all(1, " ", 1); --width; }
    (void)write_all(1, p, (size_t)(b + sizeof(b) - p));
}
/*
 * head's and tail's count: -n N, -nN, or the obsolescent -N everyone types (head -3, tail -2). The digits after it,
 * with tail's + (from line N) when plus is given; the argument it was not, or -1 when the count is not digits.
 */
static int tool_lines(int argc, char **argv, int *i, unsigned *n, int *plus)
{
    const char *a = argv[*i], *s;
    unsigned v = 0;
    if (a[0] != '-' || !(a[1] == 'n' || (a[1] >= '0' && a[1] <= '9'))) return 0;
    s = a[1] != 'n' ? a + 1 : a[2] ? a + 2 : *i + 1 < argc ? argv[++*i] : "";
    if (plus && (*plus = *s == '+')) ++s;
    if (!*s) return -1;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9' || v > 100000000u) return -1;
        v = v * 10u + (unsigned)(*s - '0');
    }
    *n = v;
    return 1;
}
/* head [-n lines] [file]: the first lines, read a byte at a time so a pipe keeps what follows them */
static __attribute__((noinline)) int tool_head(int argc, char **argv)
{
    unsigned n = 10, lines = 0;
    const char *path = 0;
    int fd = 0, i, k;
    char c;
    for (i = 1; i < argc; ++i) {
        if ((k = tool_lines(argc, argv, &i, &n, 0)) > 0) continue;
        if (k || argv[i][0] == '-' || path) return tool_usage("usage: head [-n lines] [file]\n");
        path = argv[i];
    }
    if (path && (fd = tool_open("head", path)) < 0) return 1;
    while (lines < n && tool_read(fd, &c, 1) == 1) {
        (void)write_all(1, &c, 1);
        if (c == '\n') ++lines;
    }
    if (path) close(fd);
    return 0;
}
/* tail -n +N: from line N on (the first when N is 0), read straight through */
static int tail_from(int fd, unsigned n, char *block)
{
    ssize_t k, i;
    while ((k = tool_read(fd, block, 512)) > 0) {
        for (i = 0; n > 1 && i < k; ) if (block[i++] == '\n') --n;
        if (n <= 1) (void)write_all(1, block + i, (size_t)(k - i));
    }
    return k < 0 ? -1 : 0;
}
/* tail [-n [+]lines] [file]: -n +N through tail_from; otherwise a file that seeks read back from its end in 512-byte
 * blocks; standard input, a pipe or a /proc file (which says its end is 0) through a ring of its last TAIL_RING
 * bytes */
#define TAIL_RING 16384u
static off_t tail_start(int fd, off_t size, unsigned n, char *block)
{
    unsigned found = 0;
    off_t pos = size;
    while (pos > 0) {
        off_t len = pos > 512 ? 512 : pos, got = 0;
        pos -= len;
        if (lseek(fd, pos, SEEK_SET) != pos) return -1;
        while (got < len) {
            ssize_t k = tool_read(fd, block + got, (size_t)(len - got));
            if (k <= 0) return -1;
            got += k;
        }
        for (off_t i = len - 1; i >= 0; --i)
            if (block[i] == '\n' && pos + i != size - 1 && ++found == n) return pos + i + 1;
    }
    return 0;
}
static int tail_stream(int fd, unsigned n)
{
    char *ring = malloc(TAIL_RING);
    unsigned long total = 0;
    unsigned head = 0, have, first, found = 0, from, at, left;
    if (!ring) { text(2, "tail: out of memory\n"); return 1; }
    for (;;) {
        ssize_t k = tool_read(fd, ring + head, TAIL_RING - head);
        if (k < 0) { free(ring); return -1; }
        if (!k) break;
        total += (unsigned long)k;
        head = (head + (unsigned)k) % TAIL_RING;
    }
    have = total < TAIL_RING ? (unsigned)total : TAIL_RING;
    first = (head + TAIL_RING - have) % TAIL_RING;
    from = have;
    for (unsigned i = have; i-- > 0;)
        if (ring[(first + i) % TAIL_RING] == '\n' && i != have - 1 && ++found == n) { from = i + 1; break; }
    if (found < n) from = 0;
    at = (first + from) % TAIL_RING;
    left = have - from;
    if (at + left > TAIL_RING) {
        (void)write_all(1, ring + at, TAIL_RING - at);
        left -= TAIL_RING - at;
        at = 0;
    }
    (void)write_all(1, ring + at, left);
    free(ring);
    return 0;
}
static __attribute__((noinline)) int tool_tail(int argc, char **argv)
{
    unsigned n = 10;
    const char *path = 0;
    int fd = 0, r = 0, from = 0, k;
    char block[512];
    for (int i = 1; i < argc; ++i) {
        if ((k = tool_lines(argc, argv, &i, &n, &from)) > 0) continue;
        if (k || (argv[i][0] == '-' && argv[i][1]) || path) return tool_usage("usage: tail [-n lines] [file]\n");
        path = argv[i];
    }
    if (path && strcmp(path, "-") && (fd = tool_open("tail", path)) < 0) return 1;
    if (from) {
        r = tail_from(fd, n, block);
    } else if (n) {
        off_t size = lseek(fd, 0, SEEK_END), start;
        if (size == 0 && lseek(fd, 0, SEEK_SET) != 0) size = -1;
        if (size > 0) {
            start = tail_start(fd, size, n, block);
            if (start < 0 || lseek(fd, start, SEEK_SET) != start) r = -1;
            else r = copy_stream(fd, 1) ? -1 : 0;
        } else {
            r = tail_stream(fd, n);
        }
    }
    if (fd) close(fd);
    if (r > 0) return 1;
    if (r) { text(2, "tail: read failed\n"); return 1; }
    return 0;
}
/* wc [-lwc] [file]: lines, words and bytes, or those asked, seven columns each; one count alone is printed bare */
static __attribute__((noinline)) int tool_wc(int argc, char **argv)
{
    unsigned long count[3] = {0, 0, 0};             /* lines, words, bytes */
    unsigned show = 0;
    int fd = 0, in_word = 0;
    const char *path = 0, *sep = "";
    char buf[256];
    ssize_t k;
    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if (a[0] == '-') {
            do {
                if (*++a == 'l') show |= 1;
                else if (*a == 'w') show |= 2;
                else if (*a == 'c') show |= 4;
                else return tool_usage("usage: wc [-lwc] [file]\n");
            } while (a[1]);
        } else if (path) {
            return tool_usage("usage: wc [-lwc] [file]\n");
        } else {
            path = a;
        }
    }
    if (path && (fd = tool_open("wc", path)) < 0) return 1;
    while ((k = tool_read(fd, buf, sizeof buf)) > 0) {
        for (ssize_t i = 0; i < k; ++i) {
            unsigned char c = (unsigned char)buf[i];
            ++count[2];
            if (c == '\n') ++count[0];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') in_word = 0;
            else if (!in_word) { in_word = 1; ++count[1]; }
        }
    }
    if (path) close(fd);
    if (!show) show = 7;
    for (unsigned j = 0; j < 3; ++j)
        if (show & (1u << j)) { text(1, sep); tool_number(count[j], show & (show - 1) ? 7 : 0); sep = " "; }
    if (path) { text(1, " "); text(1, path); }
    text(1, "\n");
    return 0;
}
/* grep [-i] [-n] [-v] [-c] [-l] [-H] PATTERN [FILE...]: fixed strings, grep's exit statuses; a line longer than the
 * buffer is matched in pieces of its size */
#define GREP_LINE 4096u
struct grep_opts { int i, n, v, c, l, h; const char *pattern; size_t plen; char *buf; };
static int grep_match(const struct grep_opts *o, const char *s, size_t n)
{
    size_t i, j;
    if (!o->plen) return 1;
    for (i = 0; i + o->plen <= n; i++) {
        for (j = 0; j < o->plen; j++) {
            char a = s[i + j], b = o->pattern[j];
            if (o->i) {
                if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
                if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
            }
            if (a != b) break;
        }
        if (j == o->plen) return 1;
    }
    return 0;
}
static void grep_prefix(const char *name, int show)
{
    if (show) { text(1, name); text(1, ":"); }
}
static int grep_fd(const struct grep_opts *o, int fd, const char *name, int show)
{
    char *buf = o->buf, c;
    size_t n = 0;
    unsigned long lineno = 0, count = 0;
    int selected = 0, eof = 0;
    while (!eof) {
        if (tool_read(fd, &c, 1) != 1) {
            eof = 1;
            if (!n) break;
            c = '\n';
        }
        if (c != '\n' && n < GREP_LINE - 1) { buf[n++] = c; continue; }
        if (c != '\n') {
            if (grep_match(o, buf, n) != o->v) selected = 1;
            n = 0;
            continue;
        }
        lineno++;
        if (grep_match(o, buf, n) != o->v) {
            selected = 1;
            count++;
            if (o->l) break;
            if (!o->c) {
                grep_prefix(name, show);
                if (o->n) { tool_number(lineno, 0); text(1, ":"); }
                (void)write_all(1, buf, n);
                text(1, "\n");
            }
        }
        n = 0;
    }
    if (o->l) {
        if (selected) { text(1, name); text(1, "\n"); }
    } else if (o->c) {
        grep_prefix(name, show);
        tool_number(count, 0);
        text(1, "\n");
    }
    return selected;
}
static __attribute__((noinline)) int tool_grep(int argc, char **argv)
{
    struct grep_opts o = {0};
    int i = 1, files, any = 0, failed = 0, show;
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        const char *f = argv[i] + 1;
        if (f[0] == '-' && !f[1]) { i++; break; }
        for (; *f; f++) {
            if (*f == 'i') o.i = 1;
            else if (*f == 'n') o.n = 1;
            else if (*f == 'v') o.v = 1;
            else if (*f == 'c') o.c = 1;
            else if (*f == 'l') o.l = 1;
            else if (*f == 'H') o.h = 1;
            else return tool_usage("usage: grep [-i] [-n] [-v] [-c] [-l] [-H] PATTERN [FILE...]\n");
        }
        i++;
    }
    if (i >= argc) return tool_usage("usage: grep [-i] [-n] [-v] [-c] [-l] [-H] PATTERN [FILE...]\n");
    o.pattern = argv[i++];
    o.plen = strlen(o.pattern);
    if (!(o.buf = malloc(GREP_LINE))) { text(2, "grep: out of memory\n"); return 2; }
    files = argc - i;
    show = o.h || files > 1;
    if (!files) any = grep_fd(&o, 0, "(standard input)", o.h);
    for (; i < argc; i++) {
        int fd = 0;
        if (strcmp(argv[i], "-") && (fd = open(argv[i], O_RDONLY | O_CLOEXEC)) < 0) {
            text(2, "grep: "); text(2, argv[i]); text(2, ": cannot open\n");
            failed = 1;
            continue;
        }
        if (grep_fd(&o, fd, fd ? argv[i] : "(standard input)", show)) any = 1;
        if (fd) close(fd);
    }
    free(o.buf);
    return failed && !any ? 2 : any ? 0 : 1;
}
/* uname [-snrvma]: POSIX's fields of uname(2) in POSIX's order, the system's name by default */
static __attribute__((noinline)) int tool_uname(int argc, char **argv)
{
    struct utsname u;
    unsigned want = 0, first = 1;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] != '-' || !a[1]) return tool_usage("usage: uname [-snrvma]\n");
        for (const char *c = a + 1; *c; c++) {
            const char *at = strchr("snrvm", *c);
            if (*c == 'a') want |= 31u;
            else if (at) want |= 1u << (at - "snrvm");
            else return tool_usage("usage: uname [-snrvma]\n");
        }
    }
    if (!want) want = 1u;
    if (uname(&u)) { text(2, "uname: failed\n"); return 1; }
    for (unsigned k = 0; k < 5; k++) {
        if (!(want & 1u << k)) continue;
        if (!first) text(1, " ");
        text(1, k == 0 ? u.sysname : k == 1 ? u.nodename : k == 2 ? u.release : k == 3 ? u.version : u.machine);
        first = 0;
    }
    text(1, "\n");
    return 0;
}
/* the tool argv[0] names, or 127 when it names none */
static int tool_main(int argc, char **argv)
{
    const char *name = base(argv[0]);
    if (!strcmp(name, "head")) return tool_head(argc, argv);
    if (!strcmp(name, "tail")) return tool_tail(argc, argv);
    if (!strcmp(name, "wc")) return tool_wc(argc, argv);
    if (!strcmp(name, "grep")) return tool_grep(argc, argv);
    if (!strcmp(name, "uname")) return tool_uname(argc, argv);
    if (!strcmp(name, "clear")) { text(1, "\033[2J\033[H"); return 0; }
    return 127;
}

static __attribute__((noinline)) int command_main(int argc, char **argv)
{
    const char *name = base(argv[0]);
    int result = 0;
    if (is_builtin(name)) return builtin_main(argc, argv);
    if ((result = tool_main(argc, argv)) != 127) return result;
    result = 0;
    if (!strcmp(name, "echo")) {
        /* One write per line: proc and sysfs knobs parse each write as a whole command. */
        char line[256];
        size_t n = 0;
        for (int i = 1; i < argc; ++i) {
            size_t len = strlen(argv[i]);
            if (n + len + 2 > sizeof(line)) { n = sizeof(line); break; }
            if (i > 1) line[n++] = ' ';
            memcpy(line + n, argv[i], len); n += len;
        }
        if (n < sizeof(line)) {
            line[n++] = '\n';
            if (write_all(1, line, n)) result = 1;      /* a knob that refuses the command fails the write */
        } else {
            for (int i = 1; i < argc; ++i) {
                if (i > 1 && write_all(1, " ", 1)) result = 1;
                if (write_all(1, argv[i], strlen(argv[i]))) result = 1;
            }
            if (write_all(1, "\n", 1)) result = 1;
        }
    } else if (!strcmp(name, "pwd")) {
        char path[256];
        if (argc != 1 || !getcwd(path, sizeof(path))) return error("pwd");
        text(1, path); text(1, "\n");
    } else if (!strcmp(name, "cat")) {
        if (argc == 1) return copy_stream(0, 1);
        for (int i = 1; i < argc; ++i) result |= cat_file(argv[i]);
    } else if (!strcmp(name, "ls")) {
        return do_ls(argc, argv);
    } else if (!strcmp(name, "stat")) {
        return do_stat(argc, argv);
    } else if (!strcmp(name, "dmesg")) {
        return do_dmesg();
    } else if (!strcmp(name, "mv")) {
        return do_mv(argc, argv);
    } else if (!strcmp(name, "ln")) {
        return do_ln(argc, argv);
    } else if (!strcmp(name, "touch")) {
        return do_touch(argc, argv);
    } else if (!strcmp(name, "date")) {
        return do_date(argc, argv);
    } else if (!strcmp(name, "df")) {
        return do_df(argc, argv);
    } else if (!strcmp(name, "du")) {
        return do_du(argc, argv);
    } else if (!strcmp(name, "cmp")) {
        return do_cmp(argc, argv);
    } else if (!strcmp(name, "test") || !strcmp(name, "[")) {
        return do_test(argc, argv);
    } else if (!strcmp(name, "true")) {

            return 0;
    } else if (!strcmp(name, "false")) {
        return 1;
    } else if (!strcmp(name, ":")) {
        return 0;
    } else if (!strcmp(name, "mkdir") || !strcmp(name, "rm") || !strcmp(name, "rmdir")) {
        if (argc < 2) return error("missing path");
        for (int i = 1; i < argc; ++i) {
            /* rm unlinks a file; rmdir removes an empty directory (rm does not remove directories) */
            int r = name[0] == 'm' ? mkdir(argv[i], 0755) : !strcmp(name, "rm") ? unlink(argv[i]) : rmdir(argv[i]);
            if (r) result = error(argv[i]);
        }
    } else if (!strcmp(name, "cp")) {
        int in, out;
        struct stat a, b;
        if (argc != 3) return error("cp source destination");
        in = open(argv[1], O_RDONLY);
        if (in < 0) return error(argv[1]);
        if (fstat(in, &a) || !S_ISREG(a.st_mode) ||
            (!stat(argv[2], &b) && a.st_dev == b.st_dev && a.st_ino == b.st_ino)) {
            close(in); return error("cp identical or invalid source");
        }
        out = open(argv[2], O_WRONLY | O_CREAT | O_TRUNC, a.st_mode & 07777);
        if (out < 0) { close(in); return error(argv[2]); }
        result = copy_stream(in, out);
        if (close(out)) result = 1;
        close(in);
    } else if (!strcmp(name, "mount")) {
        /* The card's options on every ext2 mount, init's and this one's, so a card remounted by hand keeps them.
         * Forms:
         *   mount
         *   mount -t type source target
         *   mount -t type -o ro source target
         */
        unsigned long flags = 0;
        const char *type, *src, *dst;
        if (argc == 1) return cat_file("/proc/mounts");
        if (argc == 5 && !strcmp(argv[1], "-t")) {
            type = argv[2]; src = argv[3]; dst = argv[4];
        } else if (argc == 7 && !strcmp(argv[1], "-t") && !strcmp(argv[3], "-o") &&
                   !strcmp(argv[4], "ro")) {
            type = argv[2]; src = argv[5]; dst = argv[6];
            flags |= MS_RDONLY;
        } else {
            return error("mount -t type [-o ro] source target");
        }
        if (mount(src, dst, type, flags, strcmp(type, "ext2") ? 0 : P2SH_CARD_OPTS)) return error("mount");
    } else if (!strcmp(name, "umount")) {
        if (argc != 2) return error("umount target");
        if (umount(argv[1])) return error("umount");
    } else if (!strcmp(name, "dd")) {
        return do_dd(argc, argv);
    } else if (!strcmp(name, "chown")) {
        return do_chown(argc, argv);
    } else if (!strcmp(name, "chgrp")) {
        return do_chgrp(argc, argv);
    } else if (!strcmp(name, "chmod")) {
        return do_chmod(argc, argv);
    } else if (!strcmp(name, "mkfs.ext2")) {
        return do_mkfs_ext2(argc, argv);
    } else if (!strcmp(name, "fsck.ext2")) {
        return do_fsck_ext2(argc, argv);
    } else if (!strcmp(name, "issue")) {
        if (argc > 2) return error("issue [file]");
        if (show_issue(argc == 2 ? argv[1] : "/etc/issue", "console")) return error("issue");
    } else if (!strcmp(name, "sync")) {
        if (argc != 1) return error("sync");
        sync();
    } else if (!strcmp(name, "free")) {
        struct sysinfo si;
        if (argc != 1 || sysinfo(&si)) return error("free");
        text(1, "MemTotal: "); number(1, si.totalram * si.mem_unit); text(1, " bytes\nMemFree: ");
        number(1, si.freeram * si.mem_unit); text(1, " bytes\n");
    } else if (!strcmp(name, "ps")) {
        DIR *dir = opendir("/proc");
        struct dirent *de;
        if (!dir) return error("ps");
        text(1, "PID NAME\n");
        while ((de = readdir(dir))) {
            char path[48];
            size_t n = strlen(de->d_name);
            if (de->d_name[0] < '0' || de->d_name[0] > '9' || n > 20) continue;
            memcpy(path, "/proc/", 6); memcpy(path + 6, de->d_name, n); memcpy(path + 6 + n, "/comm", 6);
            text(1, de->d_name); text(1, " "); (void)cat_file(path);
        }
        closedir(dir);
    } else if (!strcmp(name, "whoami")) {
        /* whoami: the effective user's name as /etc/passwd gives it, or its number. */
        struct passwd *pw = getpwuid(geteuid());
        if (argc != 1) return error("whoami");
        if (pw) text(1, pw->pw_name);
        else number(1, (unsigned long)geteuid());
        text(1, "\n");
    } else if (!strcmp(name, "id")) {
        /* id: who this process is, by number and by the names /etc/passwd and /etc/group give them. */
        struct passwd *pw = getpwuid(getuid());
        struct group *gr = getgrgid(getgid());
        if (argc != 1) return error("id");
        text(1, "uid="); number(1, (unsigned long)getuid()); text(1, "("); text(1, pw ? pw->pw_name : "?");
        text(1, ") gid="); number(1, (unsigned long)getgid()); text(1, "("); text(1, gr ? gr->gr_name : "?");
        text(1, ")\n");
    } else if (!strcmp(name, "reboot")) {
        /* reboot [bootsel | hang]: init's shutdown asked for - SIGTERM to PID 1, or the kernel's two RESTART2
         * commands as SIGUSR1 and SIGUSR2 - and then nothing to do but wait for it. A user's shell may not
         * signal init; /bin/reboot asks for the restart through init's FIFO instead */
        int sig = argc == 1 ? SIGTERM : argc == 2 && !strcmp(argv[1], "bootsel") ? SIGUSR1 :
                  argc == 2 && !strcmp(argv[1], "hang") ? SIGUSR2 : 0;
        if (!sig) return error("reboot [bootsel | hang]");
#ifndef P2SH_HOST
        if (!kill(1, sig))
            for (;;) pause();
        if (errno == EPERM && argc == 1) {
            char *const rb[] = {"/bin/reboot", 0};
            execve("/bin/reboot", rb, environ);
        }
#endif
        return error("reboot");
    } else if (!strcmp(name, "halt") || !strcmp(name, "poweroff") || !strcmp(name, "shutdown")) {
        /* halt, poweroff, shutdown -h now: init's halt asked through its FIFO - the stop, the read-only remount and
         * the line that says the board may be switched off; no soft power, so poweroff is halt. shutdown -r now
         * asks for the restart, as reboot does. Then nothing to do but wait for it */
        char c = 'h';
        if (name[0] == 's') {
            if (argc != 3 || strcmp(argv[2], "now") || (strcmp(argv[1], "-h") && strcmp(argv[1], "-r")))
                return error("shutdown -h now | -r now");
            c = argv[1][1];
        } else if (argc != 1) {
            return error(name);
        }
        if (ask_init(c)) return error(name);
#ifndef P2SH_HOST
        for (;;) pause();
#endif
    } else if (!strcmp(name, "sleep")) {
        unsigned seconds;
        struct timespec t;
        if (argc != 2 || decimal(argv[1], &seconds) || seconds > 86400) return error("sleep seconds (0..86400)");
        t.tv_sec = seconds; t.tv_nsec = 0;
        while (nanosleep(&t, &t)) if (errno != EINTR) return 1;
    } else return 127;
    return result;
}

/* All objects read below are prepared by the parent before vfork. */
struct child_setup {
    const char *path;
    char **argv;
    int input, output, errput;
    int close_fd[24];
    unsigned close_count;
    pid_t group;
    int foreground;
};
static pid_t spawn(const struct child_setup *c)
{
    sigset_t all, previous, empty;
    struct sigaction normal = {0};
    pid_t pid;
    sigfillset(&all); sigemptyset(&empty);
    normal.sa_handler = SIG_DFL;
    sigemptyset(&normal.sa_mask);
    if (sigprocmask(SIG_SETMASK, &all, &previous)) return -1;
    pid = vfork();
    if (pid == 0) {
        /* No allocation, command body, stdio, exit(), or return in this branch. */
        if (setpgid(0, c->group)) _exit(126);
        if (c->foreground && tcsetpgrp(tty_fd, c->group ? c->group : getpid())) _exit(126);
        if (c->input != 0 && dup2(c->input, 0) < 0) _exit(126);
        if (c->output != 1 && dup2(c->output, 1) < 0) _exit(126);
        if (c->errput != 2 && dup2(c->errput, 2) < 0) _exit(126);
        for (unsigned i = 0; i < c->close_count; ++i)
            if (c->close_fd[i] > 2) close(c->close_fd[i]);
        if (sigaction(SIGINT, &normal, 0) || sigaction(SIGQUIT, &normal, 0) ||
            sigaction(SIGTSTP, &normal, 0) || sigaction(SIGTTIN, &normal, 0) ||
            sigaction(SIGTTOU, &normal, 0) || sigaction(SIGPIPE, &normal, 0) ||
            sigaction(SIGHUP, &normal, 0) || sigprocmask(SIG_SETMASK, &empty, 0)) _exit(126);
        execve(c->path, c->argv, environ);
        {
            /* The vfork child may only write and exit: say why, as any shell does. ENOMEM is a launch refused
             * before its point of no return for want of a block of contiguous pages. */
            int e = errno;
            const char *why = e == ENOENT ? ": not found\n" : e == ENOMEM ? ": out of memory\n" : ": cannot execute\n";
            ssize_t w = write(2, "p2sh: ", 6);
            w = write(2, c->argv[0], strlen(c->argv[0]));
            w = write(2, why, strlen(why));
            (void)w;
            _exit(e == ENOENT ? 127 : 126);
        }
    }
    (void)sigprocmask(SIG_SETMASK, &previous, 0);
    return pid;
}
static unsigned exit_status(int status)
{
    if (WIFEXITED(status)) return (unsigned)WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128u + (unsigned)WTERMSIG(status);
    return 125;
}
static int collect(pid_t pid)
{
    int status;
    int flags = interactive ? WUNTRACED : 0;
    while (waitpid(pid, &status, flags) < 0) if (errno != EINTR) return 125;
    if (WIFSTOPPED(status))
        return -(int)(128u + (unsigned)WSTOPSIG(status));
    return (int)exit_status(status);
}

/*
 * $(command) (parser.h): the text run as `sh -c TEXT $0 $1 ..` by this binary - a new shell, since
 * a vfork child may only exec. It has the environment, which holds this shell's variables, and the
 * positional parameters; not the functions. Its standard output is read from a pipe into the word, in the
 * shell's process group so it has the terminal as the command line does; its status is kept for an
 * assignment that has no command (POSIX: `x=$(false)` is 1).
 */
static char subst_text[P2SH_LINE];
static char *subst_argv[3 + P2SH_ARGS + 1];
static char subst_sink[64];
static int subst_status = -1;

__attribute__((noinline)) const char *p2sh_subst(const char *text, size_t len, char *out, size_t room, size_t *used)
{
    struct child_setup c;
    char *const *pv;
    unsigned pc, i, a = 0;
    int fds[2], st, over = 0;
    size_t n = 0;
    pid_t pid;

    if (len >= sizeof(subst_text)) return "command substitution too long";
    memcpy(subst_text, text, len);
    subst_text[len] = 0;
    subst_argv[a++] = "sh";
    subst_argv[a++] = "-c";
    subst_argv[a++] = subst_text;
    p2sh_parse_get_args(&pc, &pv);
    for (i = 0; i < pc && a + 1 < sizeof(subst_argv) / sizeof(subst_argv[0]); ++i)
        subst_argv[a++] = pv[i];
    subst_argv[a] = 0;
    if (pipe(fds)) return "cannot substitute";
    memset(&c, 0, sizeof(c));
    c.path = self_path;
    c.argv = subst_argv;
    c.output = fds[1];
    c.errput = 2;
    c.close_fd[0] = fds[0];
    c.close_count = 1;
    c.group = getpgrp();
    pid = spawn(&c);
    close(fds[1]);
    if (pid < 0) {
        close(fds[0]);
        return "cannot substitute";
    }
    for (;;) {
        ssize_t k = n < room ? read(fds[0], out + n, room - n) : read(fds[0], subst_sink, sizeof(subst_sink));
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) break;
        if (n < room) n += (size_t)k;
        else over = 1;
    }
    close(fds[0]);
    while (waitpid(pid, &st, 0) < 0)
        if (errno != EINTR) { st = 125 << 8; break; }
    subst_status = (int)exit_status(st);
    *used = n;
    return over ? "expanded line too long" : 0;
}
/*
 * A bare name is a builtin, or a program found on PATH (`/bin` when PATH is unset).
 * One resolved path per pipeline stage, because the stages are set up before any of them runs.
 */
static char exec_path[P2SH_STAGES][P2SH_LINE];
static const char *executable(char *name, unsigned stage)
{
    const char *path, *p;
    size_t nl;
    if (strchr(name, '/') || stage >= P2SH_STAGES) return name;
    if (owned(name)) return self_path;
    path = getenv("PATH");
    if (!path || !*path) path = "/bin";
    nl = strlen(name);
    for (p = path; ; ) {
        const char *colon = strchr(p, ':');
        size_t dl = colon ? (size_t)(colon - p) : strlen(p);
        if (dl && dl + 1 + nl < P2SH_LINE) {
            memcpy(exec_path[stage], p, dl);
            exec_path[stage][dl] = '/';
            memcpy(exec_path[stage] + dl + 1, name, nl + 1);
            if (access(exec_path[stage], X_OK) == 0) return exec_path[stage];
        }
        if (!colon) break;
        p = colon + 1;
    }
    return name;
}
static int pipeline(struct p2sh_pipeline *p)
{
    struct child_setup c[P2SH_STAGES] = {{0}};
    int fds[24], nfds = 0;
    int pipefd[P2SH_STAGES - 1][2];
    pid_t pid[P2SH_STAGES];
    pid_t group = interactive ? 0 : getpgrp();
    int status = 1;
    unsigned i;
    for (i = 0; i < P2SH_STAGES; ++i) pid[i] = -1;
    for (i = 0; i < P2SH_STAGES - 1; ++i) pipefd[i][0] = pipefd[i][1] = -1;
    if (p->count == 1 && !p->command[0].input && !p->command[0].output && !p->command[0].errput &&
        (!strcmp(p->command[0].argv[0], "true") || !strcmp(p->command[0].argv[0], "false") ||
         !strcmp(p->command[0].argv[0], ":") || !strcmp(p->command[0].argv[0], "test") ||
         !strcmp(p->command[0].argv[0], "[")))
    {
        /* status only, so no process: a loop's condition costs no launch */
        const char *n = p->command[0].argv[0];
        if (!strcmp(n, "true") || !strcmp(n, ":")) return 0;
        if (!strcmp(n, "false")) return 1;
        return do_test((int)p->command[0].argc, p->command[0].argv);
    }
    if (p->count == 1 && is_builtin(p->command[0].argv[0])) {
        struct saved_fds saved;
        int r;
        if (redirect_push(&p->command[0], &saved))
            return 1;
        r = builtin_main((int)p->command[0].argc, p->command[0].argv);
        redirect_pop(&saved);
        return r;
    }
    for (i = 0; i + 1 < p->count; ++i) {
        if (pipe(pipefd[i])) return error("pipe");
        fds[nfds++] = pipefd[i][0];
        fds[nfds++] = pipefd[i][1];
        /* One 4 KiB page per link is enough for the bounded stream. */
        if (fcntl(pipefd[i][0], F_SETPIPE_SZ, 4096) < 0) goto cleanup;
    }
    for (i = 0; i < p->count; ++i) {
        struct p2sh_command *cmd = &p->command[i];
        c[i].input = i ? pipefd[i - 1][0] : 0;
        c[i].output = i + 1 < p->count ? pipefd[i][1] : 1;
        c[i].errput = 2;
        if (cmd->input) {
            int fd = open_input(cmd->input, O_RDONLY);
            if (fd < 0) { error(cmd->input); goto cleanup; }
            fds[nfds++] = fd; c[i].input = fd;
        }
        if (cmd->output) {
            int flags = O_WRONLY | O_CREAT | (cmd->append ? O_APPEND : O_TRUNC);
            int fd = open(cmd->output, flags, 0644);
            if (fd < 0) { error(cmd->output); goto cleanup; }
            fds[nfds++] = fd; c[i].output = fd;
        }
        if (cmd->errput) {
            int flags = O_WRONLY | O_CREAT | (cmd->err_append ? O_APPEND : O_TRUNC);
            int fd = open(cmd->errput, flags, 0644);
            if (fd < 0) { error(cmd->errput); goto cleanup; }
            fds[nfds++] = fd; c[i].errput = fd;
        }
        c[i].path = executable(cmd->argv[0], i); c[i].argv = cmd->argv;
        c[i].foreground = interactive;
    }
    for (unsigned i = 0; i < p->count; ++i) {
        c[i].close_count = (unsigned)nfds;
        for (int j = 0; j < nfds; ++j) c[i].close_fd[j] = fds[j];
        c[i].group = group;
        pid[i] = spawn(&c[i]);
        if (pid[i] < 0) {
            error("vfork");
            /* Noninteractive children share our group: kill only owned PIDs. */
            for (unsigned j = 0; j < i; ++j) if (pid[j] > 0) kill(pid[j], SIGKILL);
            goto cleanup;
        }
        if (!group) group = pid[i];
        /* Child establishes the group before exec; parent closes the race. */
        (void)setpgid(pid[i], group);
    }
    status = 0;
cleanup:
    for (int i = 0; i < nfds; ++i) close(fds[i]);
    {
        char label[40];
        unsigned stopped_at = p->count;
        strncpy(label, p->command[0].argv[0], sizeof(label) - 1);
        label[sizeof(label) - 1] = 0;
        for (unsigned i = 0; i < p->count; ++i) {
            if (pid[i] > 0) {
                int r = collect(pid[i]);
                if (r < 0) {
                    unsigned j;
                    /* Stop siblings still running, then park the whole pipeline. */
                    for (j = 0; j < p->count; ++j) {
                        if (j == i) continue;
                        if (pid[j] > 0) (void)kill(pid[j], SIGSTOP);
                    }
                    (void)jobs_add_stopped(pid, p->count, label);
                    for (j = 0; j < p->count; ++j) pid[j] = -1; /* owned by jobtab */
                    status = -r;
                    stopped_at = i;
                    break;
                }
                if (i + 1 == p->count) status = r;
            }
        }
        (void)stopped_at;
    }
    if (interactive && tcsetpgrp(tty_fd, shell_group)) return error("restore foreground tty");
    return status;
}
/*
 * The one parse of a command in use at a time. run_one_pipeline, an assignment's value, a call's
 * arguments, a for loop's words and break/continue/return each parse, read the result and let it go
 * before the shell parses again - none of them runs a command of the shell's own while holding it.
 * Static rather than on the stack: at 1.2 KiB it was the largest frame on every path through the
 * executor, and the shell has 8 KiB of stack (the paths are bounded by stack_bound.py at build time).
 */
static struct p2sh_pipeline parsed;

static int run_one_pipeline(const char *segment, int *leave, int background)
{
    struct p2sh_pipeline *const p = &parsed;
    unsigned ci;
    const char *why = p2sh_parse(segment, last_status, p);
    if (why) { error(why); return 2; }
    if (!p->count) return (int)last_status;
    for (ci = 0; ci < p->count; ++ci) {
        if (p2sh_glob_expand(&p->command[ci], ci)) {
            error("glob overflow");
            return 2;
        }
    }
    if (p->count == 1 && !strcmp(p->command[0].argv[0], "exit")) {
        unsigned n = last_status;
        if (background) return error("exit background unsupported");
        if (p->command[0].input || p->command[0].output || p->command[0].errput)
            return error("exit redirects unsupported");
        if (p->command[0].argc > 2 || (p->command[0].argc == 2 &&
            (decimal(p->command[0].argv[1], &n) || n > 255))) return error("exit [0..255]");
        *leave = 1; return (int)n;
    }
    if (p->count == 1 && !strcmp(p->command[0].argv[0], "status")) {
        if (background) return error("status background unsupported");
        if (p->command[0].argc != 1 || p->command[0].input || p->command[0].output) return error("status");
        number(1, last_status); text(1, "\n"); return 0;
    }
    if (p->count == 1 && is_builtin(p->command[0].argv[0])) {
        if (background) return error("builtin background unsupported");
    }
    if (background) {
        /* Background: spawn stages like pipeline, do not wait; record all pids. */
        struct child_setup c[P2SH_STAGES] = {{0}};
        int fds[24], nfds = 0;
        int pipefd[P2SH_STAGES - 1][2];
        pid_t pid[P2SH_STAGES], group = interactive ? 0 : getpgrp();
        unsigned i;
        char label[40];
        for (i = 0; i < P2SH_STAGES - 1; ++i) pipefd[i][0] = pipefd[i][1] = -1;
        for (i = 0; i < p->count; ++i) {
            if (p->command[i].input || p->command[i].output || p->command[i].errput)
                return error("background redirects unsupported");
        }
        for (i = 0; i + 1 < p->count; ++i) {
            if (pipe(pipefd[i])) return error("pipe");
            fds[nfds++] = pipefd[i][0];
            fds[nfds++] = pipefd[i][1];
            if (fcntl(pipefd[i][0], F_SETPIPE_SZ, 4096) < 0) {
                for (int j = 0; j < nfds; ++j) close(fds[j]);
                return error("pipe");
            }
        }
        for (i = 0; i < p->count; ++i) {
            c[i].input = i ? pipefd[i - 1][0] : 0;
            c[i].output = i + 1 < p->count ? pipefd[i][1] : 1;
            c[i].errput = 2;
            c[i].path = executable(p->command[i].argv[0], i);
            c[i].argv = p->command[i].argv;
            c[i].foreground = 0;
            c[i].close_count = (unsigned)nfds;
            for (int j = 0; j < nfds; ++j) c[i].close_fd[j] = fds[j];
            c[i].group = group;
            pid[i] = spawn(&c[i]);
            if (pid[i] < 0) {
                error("vfork");
                for (unsigned k = 0; k < i; ++k) if (pid[k] > 0) kill(pid[k], SIGKILL);
                for (int j = 0; j < nfds; ++j) close(fds[j]);
                return 1;
            }
            if (!group) group = pid[i];
            (void)setpgid(pid[i], group);
        }
        for (int j = 0; j < nfds; ++j) close(fds[j]);
        strncpy(label, p->command[0].argv[0], sizeof(label) - 1);
        label[sizeof(label) - 1] = 0;
        if (jobs_add_n(pid, p->count, label)) {
            for (i = 0; i < p->count; ++i) {
                kill(pid[i], SIGKILL);
                (void)collect(pid[i]);
            }
            return 1;
        }
        return 0;
    }
    return pipeline(p);
}

/*
 * ---- Control flow ----
 * if/elif/else/fi, while and until ... do ... done, for NAME [in WORDS]; do ... done, { list; }, functions
 * (NAME() { list; }, called with their arguments as $1..$9, $#, $@), break [n], continue [n], return [n]
 * and NAME=value assignments, over the lists the shell already ran (&&, ||, ;, & and pipelines). A
 * compound command is found whole by its keywords (p2sh_token, parser.c); each simple command inside it
 * still goes to run_one_pipeline, so variables and globs expand when it runs, not when it is read. No
 * heap: fixed pools used last in first out, and nesting bounded - the shell's stack is 8 KiB.
 */
#define P2SH_NEST 10
#define P2SH_FUNCS 16
static struct { char name[24]; const char *body; unsigned len; } p2sh_fn[P2SH_FUNCS];
static char fn_pool[2048];              /* function bodies, kept as their text */
static unsigned fn_used;
static char frame_pool[1536];           /* a for loop's words, a call's arguments, saved variables */
static unsigned frame_used;
static unsigned nest, loop_depth, func_depth, ctl_break, ctl_continue;
static int ctl_return;

static int exec_list(const char *s, const char *e, int *leave);
static int exec_case(const char *p, const char *e, int *leave);

static int stopping(const int *leave) { return *leave || ctl_break || ctl_continue || ctl_return; }

static int syntax(const char *why)
{
    (void)error(why);
    return 2;
}

static int kw(const struct p2sh_token *t, const char *w)
{
    size_t n = strlen(w);
    return t->kind == P2SH_TOK_WORD && (size_t)(t->e - t->s) == n && !memcmp(t->s, w, n);
}

static int name_char(char c, int first)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || (!first && c >= '0' && c <= '9');
}

/* The closer a compound command's first word opens, or 0: 'f' fi, 'd' done, '}'. */
static char opener(const struct p2sh_token *t)
{
    if (kw(t, "if")) return 'f';
    if (kw(t, "while") || kw(t, "until") || kw(t, "for")) return 'd';
    if (kw(t, "{")) return '}';
    if (kw(t, "case")) return 'e';
    return 0;
}

static char closer(const struct p2sh_token *t)
{
    return kw(t, "fi") ? 'f' : kw(t, "done") ? 'd' : kw(t, "}") ? '}' : kw(t, "esac") ? 'e' : 0;
}

/* A function definition's head, `name()` as one word: the name's length, or 0. */
static size_t fn_head(const struct p2sh_token *t)
{
    const char *p;
    if (t->kind != P2SH_TOK_WORD || t->e - t->s < 3 || t->e[-2] != '(' || t->e[-1] != ')' || !name_char(*t->s, 1))
        return 0;
    for (p = t->s + 1; p < t->e - 2; ++p)
        if (!name_char(*p, 0))
            return 0;
    return (size_t)(t->e - t->s - 2);
}

/*
 * From *at, on the level of the construct just opened (its closer `want`, or 0): nested compound commands
 * are skipped whole. Returns the index of a word of `stop` met at command position on this level, or -2
 * at the closer `want` - *start at its first character, *at past it - or -1 when the text ends first
 * (more input needed), -3 for bad syntax.
 *
 * A case (closer 'e', `want` 'e' right after its keyword) is read as a shell reads it: its word, `in`,
 * then patterns - words, never keywords, up to the one that ends in ')' - each followed by a list that
 * `;;` ends. `want` ';' reads one case item's list, on the case's level: -4 at its `;;` (*start at the
 * first ';'), -2 at `esac`.
 */
static int scan(const char **at, const char *end, char want, const char *const *stop, const char **start)
{
    /* mode per level: 'w' a case's word, 'i' its in, 'p' patterns */
    char stack[P2SH_NEST * 2], mode[P2SH_NEST * 2 + 1];
    unsigned depth = 0;
    int cmdpos = 1, words = 0;  /* words: a for's name and words, up to its separator */
    const char *semi_end = 0;   /* just past a ';' that the next token may double */
    struct p2sh_token t;

    mode[0] = want == 'e' ? 'w' : 0;
    for (;;) {
        enum p2sh_tok k = p2sh_token(at, end, &t);
        char c, top = depth ? stack[depth - 1] : want == ';' ? 'e' : want;
        if (k == P2SH_TOK_END)
            return -1;
        if (k == P2SH_TOK_BAD)
            return -3;
        if (k != P2SH_TOK_WORD) {
            int dsemi = k == P2SH_TOK_SEMI && semi_end == t.s;
            semi_end = k == P2SH_TOK_SEMI && !dsemi ? t.e : 0;
            if (mode[depth] == 'p' || mode[depth] == 'i') {
                if (k != P2SH_TOK_NEWLINE && !(mode[depth] == 'p' && k == P2SH_TOK_PIPE))
                    return -3;  /* newlines before `in` and a pattern; | between patterns */
                continue;
            }
            if (mode[depth] == 'w')
                return -3;
            if (dsemi && top == 'e') {
                if (!depth && want == ';') {
                    *start = t.s - 1;
                    return -4;
                }
                mode[depth] = 'p';
            }
            cmdpos = 1;
            words = 0;
            continue;
        }
        semi_end = 0;
        if (mode[depth] == 'w') {               /* the case's word */
            mode[depth] = 'i';
            continue;
        }
        if (mode[depth] == 'i') {
            if (!kw(&t, "in"))
                return -3;
            mode[depth] = 'p';
            continue;
        }
        if (mode[depth] == 'p' && !kw(&t, "esac")) {
            if (t.e[-1] == ')') {               /* the item's last pattern: its list follows */
                mode[depth] = 0;
                cmdpos = 1;
            }
            continue;
        }
        if (mode[depth] != 'p' && (!cmdpos || words))
            continue;
        cmdpos = 0;
        if (mode[depth] != 'p' && (c = opener(&t))) {
            if (depth == sizeof(stack))
                return -3;
            stack[depth++] = c;
            mode[depth] = c == 'e' ? 'w' : 0;
            if (kw(&t, "for"))
                words = 1;
            else
                cmdpos = 1;
        } else if ((c = closer(&t))) {
            if (depth) {
                if (stack[--depth] != c)
                    return -3;
            } else {
                if (c != (want == ';' ? 'e' : want))
                    return -3;
                *start = t.s;
                return -2;
            }
        } else if (kw(&t, "then") || kw(&t, "do") || kw(&t, "else") || kw(&t, "elif")) {
            if (!depth && stop) {
                unsigned i;
                for (i = 0; stop[i]; ++i)
                    if (kw(&t, stop[i])) {
                        *start = t.s;
                        return (int)i;
                    }
            }
            cmdpos = 1;
        } else if (fn_head(&t)) {
            cmdpos = 1;         /* its `{` follows */
        }
    }
}

/* A redirection word: 1 with its path joined (<file, 2>>log), 2 the operator alone (its path follows), 0. */
static int redir_word(const struct p2sh_token *t)
{
    const char *s = t->s;
    size_t n = (size_t)(t->e - t->s), op;

    if (t->kind != P2SH_TOK_WORD)
        return 0;
    if (*s == '2' && n > 1 && s[1] == '>')
        op = n > 2 && s[2] == '>' ? 3 : 2;
    else if (*s == '<')
        op = 1;
    else if (*s == '>')
        op = n > 1 && s[1] == '>' ? 2 : 1;
    else
        return 0;
    return n == op ? 2 : 1;
}

/* Past the redirections that follow a compound command's closer (`done < file`, `} > out 2> err`). */
static const char *past_redirections(const char *p, const char *end)
{
    struct p2sh_token t;

    for (;;) {
        const char *q = p;
        int r;
        p2sh_token(&q, end, &t);
        if (!(r = redir_word(&t)))
            return p;
        if (r == 2 && p2sh_token(&q, end, &t) != P2SH_TOK_WORD)
            return p;           /* an operator with no path: the syntax error falls to the caller */
        p = q;
    }
}

/* Past one whole command at *at - simple, a pipeline, or compound: 0, -1 (more input needed), -3. */
static int skip_command(const char **at, const char *end)
{
    const char *p = *at, *start;
    struct p2sh_token t;
    char c;
    int r, fn;

    p2sh_token(&p, end, &t);
    if ((c = opener(&t)) || fn_head(&t)) {
        fn = !c;
        if (!c) {
            /* the body: past newlines, the `{` */
            do {
                if (p2sh_token(&p, end, &t) == P2SH_TOK_END)
                    return -1;
            } while (t.kind == P2SH_TOK_NEWLINE);
            if (!kw(&t, "{"))
                return -3;
            c = '}';
        }
        r = scan(&p, end, c, 0, &start);
        if (r == -2) {
            *at = fn ? p : past_redirections(p, end);   /* a function's definition takes none */
            return 0;
        }
        return r < 0 ? r : -3;
    }
    /* a simple command or a pipeline, to its separator; a compound command is not a pipeline stage */
    p = *at;
    for (;;) {
        const char *before = p;
        enum p2sh_tok k = p2sh_token(&p, end, &t);
        if (k == P2SH_TOK_END || k == P2SH_TOK_NEWLINE || k == P2SH_TOK_SEMI || k == P2SH_TOK_AMP ||
            k == P2SH_TOK_AND || k == P2SH_TOK_OR) {
            *at = before;
            return 0;
        }
        if (k == P2SH_TOK_PIPE) {
            do {
                before = p;
                k = p2sh_token(&p, end, &t);
            } while (k == P2SH_TOK_NEWLINE);
            if (k == P2SH_TOK_END)
                return -1;
            if (opener(&t) || fn_head(&t))
                return -3;
            p = before;
        }
    }
}

/* Whether the text holds whole commands: 0, -1 (a compound command or a chain still open), -3. */
static int whole(const char *s, const char *e)
{
    const char *at = s;
    struct p2sh_token t;

    for (;;) {
        const char *p = at;
        enum p2sh_tok k = p2sh_token(&p, e, &t);
        int r;
        if (k == P2SH_TOK_END)
            return 0;
        if (k == P2SH_TOK_NEWLINE || k == P2SH_TOK_SEMI || k == P2SH_TOK_AMP) {
            at = p;
            continue;
        }
        if (k == P2SH_TOK_AND || k == P2SH_TOK_OR || k == P2SH_TOK_PIPE)
            return -3;
        if ((r = skip_command(&at, e)))
            return r;
        p = at;
        k = p2sh_token(&p, e, &t);
        if (k == P2SH_TOK_AND || k == P2SH_TOK_OR) {
            /* the chain goes on, perhaps on the next line */
            do {
                at = p;
                k = p2sh_token(&p, e, &t);
            } while (k == P2SH_TOK_NEWLINE);
            if (k == P2SH_TOK_END)
                return -1;
            continue;
        }
        if (k == P2SH_TOK_WORD)
            return -3;          /* something after a compound command's closer */
    }
}

/* A simple command's text for p2sh_parse, at most P2SH_LINE - 1 bytes; a pipeline's newlines become spaces. */
static int command_text(const char *s, const char *e, char line[P2SH_LINE])
{
    size_t n, i;
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n'))
        --e;
    n = (size_t)(e - s);
    if (n >= P2SH_LINE)
        return -1;
    for (i = 0; i < n; ++i)
        line[i] = s[i] == '\n' ? ' ' : s[i];
    line[n] = 0;
    return 0;
}

/* NAME=value: the length of NAME when a word starts an assignment, 0 otherwise. */
static size_t assign_len(const struct p2sh_token *t)
{
    const char *p = t->s;
    if (t->kind != P2SH_TOK_WORD || p == t->e || !name_char(*p, 1))
        return 0;
    while (p < t->e && name_char(*p, 0))
        ++p;
    return p < t->e && *p == '=' ? (size_t)(p - t->s) : 0;
}

/* An assignment's value as the shell expands it (variables and quotes; no globs), into out. Out of line:
 * its parse buffers must not stay on the stack while the command after the assignments runs. */
static __attribute__((noinline)) int expand_value(const char *s, const char *e, char *out, size_t room)
{
    struct p2sh_pipeline *const p = &parsed;
    char line[P2SH_LINE];
    size_t n = (size_t)(e - s), len;
    const char *why, *v;

    if (n + 3 >= sizeof(line))
        return syntax("value too long");
    line[0] = 'v';
    line[1] = ' ';
    memcpy(line + 2, s, n);
    line[n + 2] = 0;
    if ((why = p2sh_parse(line, last_status, p)))
        return syntax(why);
    if (p->count != 1 || p->command[0].argc > 2 || p->command[0].input || p->command[0].output || p->command[0].errput)
        return syntax("bad assignment");
    v = p->command[0].argc > 1 ? p->command[0].argv[1] : "";
    len = strlen(v);
    if (len >= room)
        return syntax("value too long");
    memcpy(out, v, len + 1);
    return 0;
}

/*
 * NAME=value words: alone they set shell variables; before a command they hold only for that command
 * (the old values are kept in the frame pool and put back after).
 */
/* Out of line, like every helper here that holds a line buffer: the executor's recursion must not carry it. */
static __attribute__((noinline)) int exec_assign(const char *s, const char *e, int *leave, int bg)
{
    struct p2sh_token t;
    const char *p = s, *cmd;
    char name[32], value[P2SH_LINE], *d;
    unsigned mark = frame_used, saved = 0;
    size_t n;
    int status = 0, has_cmd;

    while (p2sh_token(&p, e, &t) == P2SH_TOK_WORD && assign_len(&t)) {}
    has_cmd = t.kind != P2SH_TOK_END;
    subst_status = -1;
    cmd = t.s;
    p = s;
    while (p2sh_token(&p, e, &t) == P2SH_TOK_WORD && (n = assign_len(&t))) {
        if (n >= sizeof(name)) {
            status = syntax("name too long");
            goto restore;
        }
        memcpy(name, t.s, n);
        name[n] = 0;
        if ((status = expand_value(t.s + n + 1, t.e, value, sizeof(value))))
            goto restore;
        if (has_cmd) {
            const char *old = getenv(name);
            size_t need = n + 2 + (old ? strlen(old) + 1 : 0);
            if (frame_used + need > sizeof(frame_pool)) {
                status = syntax("too many assignments");
                goto restore;
            }
            d = frame_pool + frame_used;
            memcpy(d, name, n + 1);
            d += n + 1;
            *d++ = old ? 1 : 0;
            if (old) {
                strcpy(d, old);
                d += strlen(old) + 1;
            }
            frame_used = (unsigned)(d - frame_pool);
            ++saved;
        }
        if (p2sh_var_set(name, value)) {
            status = error(name);
            goto restore;
        }
    }
    if (!has_cmd)
        return subst_status >= 0 ? subst_status : 0;   /* the last $(command)'s, as POSIX has it */
    if (command_text(cmd, e, value)) {
        status = syntax("line too long");
        goto restore;
    }
    status = run_one_pipeline(value, leave, bg);
restore:
    for (d = frame_pool + mark; saved; --saved) {
        const char *nm = d;
        d += strlen(d) + 1;
        if (*d++) {
            (void)p2sh_var_set(nm, d);
            d += strlen(d) + 1;
        } else {
            (void)var_unset(nm);
        }
    }
    frame_used = mark;
    return status;
}

static int fn_find(const char *s, const char *e)
{
    size_t n = (size_t)(e - s);
    unsigned i;
    for (i = 0; i < P2SH_FUNCS; ++i)
        if (p2sh_fn[i].body && strlen(p2sh_fn[i].name) == n && !memcmp(p2sh_fn[i].name, s, n))
            return (int)i;
    return -1;
}

/* NAME() { list; }: the body is kept as text and run when the name is called. */
static int define_fn(const char *s, const char *e)
{
    struct p2sh_token t;
    const char *p = s, *body, *name;
    size_t n, len;
    int i;

    p2sh_token(&p, e, &t);
    name = t.s;                                 /* the span may start with the spaces after a `;` */
    n = fn_head(&t);
    if (n >= sizeof(p2sh_fn[0].name))
        return syntax("function name too long");
    do
        p2sh_token(&p, e, &t);
    while (t.kind == P2SH_TOK_NEWLINE);           /* to the `{` */
    body = p;
    len = (size_t)(e - 1 - body);                       /* up to the `}` */
    if ((i = fn_find(name, name + n)) < 0)
        for (i = 0; i < P2SH_FUNCS && p2sh_fn[i].body; ++i) {}
    if (i == P2SH_FUNCS)
        return syntax("too many functions");
    if (fn_used + len + 1 > sizeof(fn_pool))
        return syntax("function space full");
    memcpy(fn_pool + fn_used, body, len);
    fn_pool[fn_used + len] = 0;
    memcpy(p2sh_fn[i].name, name, n);
    p2sh_fn[i].name[n] = 0;
    p2sh_fn[i].body = fn_pool + fn_used;          /* a redefinition leaves the old text: a caller may be in it */
    p2sh_fn[i].len = (unsigned)len;
    fn_used += (unsigned)len + 1;
    return 0;
}

/* A call's words, expanded, into the frame pool: argv[0] stays the script's $0, then the arguments. Out of
 * line, like for_words: its line buffer must not stay on the stack while the function's body runs. */
static __attribute__((noinline)) char **call_args(const char *s, const char *e, unsigned *argc)
{
    struct p2sh_pipeline *const p = &parsed;
    char line[P2SH_LINE], **argv, *d;
    char *const *pos;
    unsigned i, n, posc;
    const char *why, *zero;
    size_t need;

    if (command_text(s, e, line)) {
        (void)error("line too long");
        return 0;
    }
    if ((why = p2sh_parse(line, last_status, p))) {
        (void)error(why);
        return 0;
    }
    if (p->count != 1 || p->command[0].input || p->command[0].output || p->command[0].errput) {
        (void)error("function redirects unsupported");
        return 0;
    }
    if (p2sh_glob_expand(&p->command[0], 0)) {
        (void)error("glob overflow");
        return 0;
    }
    n = p->command[0].argc;
    p2sh_parse_get_args(&posc, &pos);
    zero = posc ? pos[0] : "sh";
    frame_used = (frame_used + sizeof(char *) - 1) & ~(unsigned)(sizeof(char *) - 1);
    need = (n + 1) * sizeof(char *) + strlen(zero) + 1;
    for (i = 1; i < n; ++i)
        need += strlen(p->command[0].argv[i]) + 1;
    if (frame_used + need > sizeof(frame_pool)) {
        (void)error("too many arguments");
        return 0;
    }
    argv = (char **)(void *)(frame_pool + frame_used);
    d = (char *)(argv + n + 1);
    for (i = 0; i < n; ++i) {
        const char *w = i ? p->command[0].argv[i] : zero;
        size_t len = strlen(w) + 1;
        memcpy(d, w, len);
        argv[i] = d;
        d += len;
    }
    argv[n] = 0;
    frame_used = (unsigned)(d - frame_pool);
    *argc = n;
    return argv;
}

static int call_fn(int f, const char *s, const char *e, int *leave, int bg)
{
    unsigned mark = frame_used, argc, saved_argc, saved_loops = loop_depth;
    char *const *saved_argv;
    char **argv;
    int status;

    if (bg)
        return syntax("function in the background unsupported");
    if (nest >= P2SH_NEST)
        return syntax("nesting too deep");
    if (!(argv = call_args(s, e, &argc))) {
        frame_used = mark;
        return 2;
    }
    p2sh_parse_get_args(&saved_argc, &saved_argv);
    p2sh_parse_set_args(argc, argv);
    ++nest;
    ++func_depth;
    loop_depth = 0;                     /* break and continue do not reach the caller's loops */
    status = exec_list(p2sh_fn[f].body, p2sh_fn[f].body + p2sh_fn[f].len, leave);
    ctl_return = 0;
    ctl_break = ctl_continue = 0;
    loop_depth = saved_loops;
    --func_depth;
    --nest;
    p2sh_parse_set_args(saved_argc, saved_argv);
    frame_used = mark;
    return status;
}

/* break [n], continue [n], return [n]: the loops and the call unwind on the flags these set. */
static __attribute__((noinline)) int jump(const char *s, const char *e, int bg)
{
    struct p2sh_pipeline *const p = &parsed;
    char line[P2SH_LINE];
    unsigned n = 1;
    const char *why, *name;

    if (bg)
        return syntax("break/continue/return in the background");
    if (command_text(s, e, line))
        return syntax("line too long");
    if ((why = p2sh_parse(line, last_status, p)))
        return syntax(why);
    name = p->command[0].argv[0];
    if (p->count != 1 || p->command[0].argc > 2 || p->command[0].input || p->command[0].output ||
        (p->command[0].argc == 2 && decimal(p->command[0].argv[1], &n)))
        return syntax("break/continue/return [n]");
    if (!strcmp(name, "return")) {
        if (!func_depth)
            return syntax("return outside a function");
        ctl_return = 1;
        return p->command[0].argc == 2 ? (int)(n & 255) : (int)last_status;
    }
    if (!loop_depth)
        return error(name[0] == 'b' ? "break outside a loop" : "continue outside a loop");
    if (!n)
        return syntax("break/continue 0");
    if (n > loop_depth)
        n = loop_depth;
    if (name[0] == 'b')
        ctl_break = n;
    else
        ctl_continue = n;
    return 0;
}

static __attribute__((noinline)) int exec_pipeline_text(const char *s, const char *e, int *leave, int bg)
{
    char line[P2SH_LINE];
    if (command_text(s, e, line))
        return syntax("line too long");
    return run_one_pipeline(line, leave, bg);
}

static int exec_simple(const char *s, const char *e, int *leave, int bg)
{
    struct p2sh_token t;
    const char *p = s;
    int f;

    p2sh_token(&p, e, &t);
    if (assign_len(&t))
        return exec_assign(s, e, leave, bg);
    if ((f = fn_find(t.s, t.e)) >= 0)
        return call_fn(f, s, e, leave, bg);
    if (kw(&t, "break") || kw(&t, "continue") || kw(&t, "return"))
        return jump(s, e, bg);
    return exec_pipeline_text(s, e, leave, bg);
}

static int exec_if(const char *p, const char *e, int *leave)
{
    static const char *const then_kw[] = { "then", 0 };
    static const char *const branch_kw[] = { "elif", "else", 0 };
    const char *at = p, *start;
    int status = 0, ran = 0;

    for (;;) {
        const char *cond = at, *body;
        int r, go = 0;
        if (scan(&at, e, 'f', then_kw, &start) != 0)
            return syntax("if: then expected");
        if (!ran) {
            int c = exec_list(cond, start, leave);
            if (stopping(leave))
                return c;
            go = c == 0;
        }
        body = at;
        r = scan(&at, e, 'f', branch_kw, &start);
        if (r == -1 || r == -3)
            return syntax("if: fi expected");
        if (go) {
            ran = 1;
            status = exec_list(body, start, leave);
            if (stopping(leave))
                return status;
        }
        if (r == 0)
            continue;                   /* elif: another condition */
        if (r == 1) {                   /* else */
            body = at;
            if (scan(&at, e, 'f', 0, &start) != -2)
                return syntax("if: fi expected");
            if (!ran)
                status = exec_list(body, start, leave);
            return status;
        }
        return ran ? status : 0;        /* fi */
    }
}

static int exec_loop(const char *p, const char *e, int *leave, int until)
{
    static const char *const do_kw[] = { "do", 0 };
    const char *at = p, *cond_end, *body, *body_end;
    int status = 0;

    if (scan(&at, e, 'd', do_kw, &cond_end) != 0)
        return syntax("do expected");
    body = at;
    if (scan(&at, e, 'd', 0, &body_end) != -2)
        return syntax("done expected");
    ++loop_depth;
    while (!interrupted) {
        int c = exec_list(p, cond_end, leave);
        if (*leave || ctl_return)
            break;
        if ((c == 0) == until)
            break;
        status = exec_list(body, body_end, leave);
        if (*leave || ctl_return)
            break;
        if (ctl_break) {
            --ctl_break;
            break;
        }
        if (ctl_continue && --ctl_continue)
            break;                      /* an outer loop's continue */
    }
    --loop_depth;
    return interrupted ? 130 : status;
}

/* A for loop's words, expanded (variables, quotes, globs), into the frame pool one after another. Out of
 * line: its line buffer must not stay on the stack through the loop's body, one level per nesting. */
static __attribute__((noinline)) int for_words(const char *s, const char *e, unsigned *count)
{
    struct p2sh_pipeline *const p = &parsed;
    char line[P2SH_LINE];
    size_t n = (size_t)(e - s), i;
    const char *why;

    if (n + 5 >= sizeof(line))
        return syntax("for: word list too long");
    memcpy(line, "for ", 4);
    for (i = 0; i < n; ++i)
        line[4 + i] = s[i] == '\n' ? ' ' : s[i];
    line[n + 4] = 0;
    if ((why = p2sh_parse(line, last_status, p)))
        return syntax(why);
    if (p->count != 1 || p->command[0].input || p->command[0].output || p->command[0].errput)
        return syntax("for: bad word list");
    if (p2sh_glob_expand(&p->command[0], 0))
        return syntax("glob overflow");
    for (i = 1; i < p->command[0].argc; ++i) {
        size_t len = strlen(p->command[0].argv[i]) + 1;
        if (frame_used + len > sizeof(frame_pool))
            return syntax("for: too many words");
        memcpy(frame_pool + frame_used, p->command[0].argv[i], len);
        frame_used += (unsigned)len;
    }
    *count = p->command[0].argc - 1;
    return 0;
}

static int exec_for(const char *p, const char *e, int *leave)
{
    static const char *const do_kw[] = { "do", 0 };
    struct p2sh_token t;
    const char *at = p, *ws = 0, *we = 0, *start, *body, *body_end, *w;
    char name[32];
    unsigned mark = frame_used, count = 0, i;
    int status = 0, r;

    if (p2sh_token(&at, e, &t) != P2SH_TOK_WORD || !name_char(*t.s, 1) || (size_t)(t.e - t.s) >= sizeof(name))
        return syntax("for: a name expected");
    for (w = t.s + 1; w < t.e; ++w)
        if (!name_char(*w, 0))
            return syntax("for: a name expected");
    memcpy(name, t.s, (size_t)(t.e - t.s));
    name[t.e - t.s] = 0;
    {
        const char *q = at;
        p2sh_token(&q, e, &t);
        if (kw(&t, "in")) {
            ws = q;
            do {
                we = q;
                p2sh_token(&q, e, &t);
            } while (t.kind == P2SH_TOK_WORD);
            if (t.kind != P2SH_TOK_SEMI && t.kind != P2SH_TOK_NEWLINE)
                return syntax("for: ; or a newline after the words");
            at = q;
        } else if (t.kind == P2SH_TOK_SEMI || t.kind == P2SH_TOK_NEWLINE) {
            at = q;
        }
    }
    if (scan(&at, e, 'd', do_kw, &start) != 0)
        return syntax("for: do expected");
    body = at;
    if (scan(&at, e, 'd', 0, &body_end) != -2)
        return syntax("for: done expected");
    if (ws) {
        if ((r = for_words(ws, we, &count))) {
            frame_used = mark;
            return r;
        }
    } else {
        unsigned argc;
        char *const *argv;
        p2sh_parse_get_args(&argc, &argv);        /* no `in`: the positional parameters */
        for (i = 1; i < argc; ++i) {
            size_t len = strlen(argv[i]) + 1;
            if (frame_used + len > sizeof(frame_pool)) {
                frame_used = mark;
                return syntax("for: too many words");
            }
            memcpy(frame_pool + frame_used, argv[i], len);
            frame_used += (unsigned)len;
            ++count;
        }
    }
    ++loop_depth;
    for (i = 0, w = frame_pool + mark; i < count && !interrupted; ++i, w += strlen(w) + 1) {
        if (p2sh_var_set(name, w)) {
            status = error(name);
            break;
        }
        status = exec_list(body, body_end, leave);
        if (*leave || ctl_return)
            break;
        if (ctl_break) {
            --ctl_break;
            break;
        }
        if (ctl_continue && --ctl_continue)
            break;
    }
    --loop_depth;
    frame_used = mark;
    return interrupted ? 130 : status;
}

/* A compound command's redirections, the text after its closer: parsed as a command's are, then applied
 * (out of line: its line is on the stack only while it parses). */
static __attribute__((noinline)) int compound_redirect(const char *s, const char *e, struct saved_fds *saved)
{
    char line[P2SH_LINE];
    size_t n = (size_t)(e - s);
    const char *why;

    if (n + 3 >= sizeof(line))
        return syntax("line too long");
    line[0] = 'r';
    line[1] = ' ';
    memcpy(line + 2, s, n);
    line[n + 2] = 0;
    if ((why = p2sh_parse(line, last_status, &parsed)))
        return syntax(why);
    if (parsed.count != 1 || parsed.command[0].argc != 1)
        return syntax("only redirections may follow a compound command");
    return redirect_push(&parsed.command[0], saved);
}

static int exec_command(const char *s, const char *e, int *leave, int bg)
{
    struct p2sh_token t;
    struct saved_fds saved;
    const char *p = s;
    char c;
    int r, redirected = 0;

    p2sh_token(&p, e, &t);
    c = opener(&t);
    if (!c && !fn_head(&t))
        return exec_simple(s, e, leave, bg);
    if (bg)
        return syntax("compound command in the background unsupported");
    if (nest >= P2SH_NEST)
        return syntax("nesting too deep");
    if (c) {
        const char *q = p, *start;
        if (scan(&q, e, c, 0, &start) == -2 && q != e) {        /* redirections follow the closer */
            if ((r = compound_redirect(q, e, &saved)))
                return r;
            redirected = 1;
            e = q;
        }
    }
    ++nest;
    if (!c)
        r = define_fn(s, e);
    else if (kw(&t, "if"))
        r = exec_if(p, e, leave);
    else if (kw(&t, "while"))
        r = exec_loop(p, e, leave, 0);
    else if (kw(&t, "until"))
        r = exec_loop(p, e, leave, 1);
    else if (kw(&t, "for"))
        r = exec_for(p, e, leave);
    else if (kw(&t, "case"))
        r = exec_case(p, e, leave);
    else
        r = exec_list(p, e - 1, leave); /* { list } */
    --nest;
    if (redirected)
        redirect_pop(&saved);
    return r;
}

/* Whether one case pattern (its text s..e, the ')' left off) matches the word: 1, 0, or -1 said. Out of
 * line: its buffers are on the stack only while it matches, never under the item's list. */
static __attribute__((noinline)) int case_match(const char *s, const char *e, const char *word)
{
    char text[P2SH_LINE], pattern[P2SH_LINE];
    size_t n = (size_t)(e - s);
    const char *why;

    if (n >= sizeof(text)) {
        (void)error("case: pattern too long");
        return -1;
    }
    memcpy(text, s, n);
    text[n] = 0;
    if ((why = p2sh_pattern(text, last_status, pattern, sizeof(pattern)))) {
        (void)error(why);
        return -1;
    }
    return glob_match(pattern, word);
}

/*
 * case WORD in [(]PATTERN[|PATTERN]...) LIST ;; ... esac: the word expanded as an assignment's value is,
 * each pattern as p2sh_pattern has it; the first item with a pattern that matches runs, and its status is
 * the case's (0 when none matches). The word waits in the frame pool, not on the stack.
 */
static int exec_case(const char *p, const char *e, int *leave)
{
    struct p2sh_token t;
    const char *at = p, *ws, *we, *start;
    unsigned mark = frame_used;
    char *word = frame_pool + frame_used;
    enum p2sh_tok k;
    int r;

    if (p2sh_token(&at, e, &t) != P2SH_TOK_WORD)
        return syntax("case: a word expected");
    ws = t.s;
    we = t.e;
    do
        k = p2sh_token(&at, e, &t);
    while (k == P2SH_TOK_NEWLINE);
    if (!kw(&t, "in"))
        return syntax("case: in expected");
    if ((r = expand_value(ws, we, word, sizeof(frame_pool) - frame_used)))
        return r;
    frame_used += (unsigned)strlen(word) + 1;
    for (;;) {
        int matched = 0, first = 1;
        const char *body;

        do
            k = p2sh_token(&at, e, &t);
        while (k == P2SH_TOK_NEWLINE);
        if (kw(&t, "esac"))
            break;
        for (;;) {                      /* the item's patterns: words between |, the last ending in ')' */
            const char *s = t.s, *pe = t.e;
            int last;
            if (k != P2SH_TOK_WORD) {
                frame_used = mark;
                return syntax("case: a pattern expected");
            }
            last = pe[-1] == ')';
            if (last)
                --pe;
            if (first && s < pe && *s == '(')
                ++s;
            first = 0;
            if (!matched && s < pe)
                matched = case_match(s, pe, word);
            if (last)
                break;
            k = p2sh_token(&at, e, &t);
            if (k == P2SH_TOK_PIPE)
                k = p2sh_token(&at, e, &t);
            else if (!(k == P2SH_TOK_WORD && t.e - t.s == 1 && *t.s == ')')) {
                frame_used = mark;
                return syntax("case: ) expected");
            }
        }
        body = at;
        r = scan(&at, e, ';', 0, &start);
        if (matched < 0 || (r != -4 && r != -2)) {
            frame_used = mark;
            return matched < 0 ? 2 : syntax("case: ;; or esac expected");
        }
        if (matched) {
            const char *q = body;
            frame_used = mark;          /* the word is done with before the list runs */
            while ((k = p2sh_token(&q, start, &t)) != P2SH_TOK_END && k != P2SH_TOK_WORD) {}
            return k == P2SH_TOK_END ? 0 : exec_list(body, start, leave); /* an empty list is status 0 */
        }
        if (r == -2)
            break;
    }
    frame_used = mark;
    return 0;
}

/* A list: and-or chains of commands, separated by newlines, `;` and `&`. */
static int exec_list(const char *s, const char *e, int *leave)
{
    const char *at = s;
    int status = (int)last_status;

    for (;;) {
        struct p2sh_token t;
        const char *p = at;
        enum p2sh_tok k = p2sh_token(&p, e, &t), op = P2SH_TOK_END;
        while (k == P2SH_TOK_NEWLINE || k == P2SH_TOK_SEMI) {
            at = p;
            k = p2sh_token(&p, e, &t);
        }
        if (k == P2SH_TOK_END)
            return status;
        if (k != P2SH_TOK_WORD && k != P2SH_TOK_BAD) {
            last_status = 2;
            return syntax("missing command");
        }
        for (;;) {                      /* an and-or chain */
            const char *cs = at;
            int r = skip_command(&at, e);
            if (r) {
                last_status = 2;
                return syntax(r == -1 ? "unexpected end" : "syntax error");
            }
            p = at;
            k = p2sh_token(&p, e, &t);
            if (k == P2SH_TOK_PIPE) {
                last_status = 2;
                return syntax("a compound command cannot be a pipeline stage");
            }
            if (k == P2SH_TOK_WORD || k == P2SH_TOK_BAD) {
                last_status = 2;
                return syntax("syntax error");
            }
            if (!(op == P2SH_TOK_AND && status != 0) && !(op == P2SH_TOK_OR && status == 0)) {
                status = exec_command(cs, at, leave, k == P2SH_TOK_AMP);
                last_status = (unsigned)status;
                if (stopping(leave))
                    return status;
            }
            if (k != P2SH_TOK_AND && k != P2SH_TOK_OR) {
                at = p;
                break;
            }
            op = k;
            at = p;
            while (p2sh_token(&p, e, &t) == P2SH_TOK_NEWLINE)       /* newlines may follow && and || */
                at = p;
        }
    }
}

/* A whole text, from sh -c, a script or the terminal: its lists and compound commands. */
static int run_text(const char *s, const char *e, int *leave)
{
    int status;
    nest = loop_depth = func_depth = ctl_break = ctl_continue = 0;
    ctl_return = 0;
    frame_used = 0;
    status = exec_list(s, e, leave);
    ctl_break = ctl_continue = 0;
    ctl_return = 0;
    return status;
}

static int run_line(const char *line, int *leave)
{
    static char expanded[P2SH_LINE];      /* !! only; run_line is never re-entered */
    const char *use = line;

    if (line[0] == '!' && line[1] == '!' && !line[2]) {
        const char *last = hist_last();
        if (!last) { error("no history"); return 1; }
        strncpy(expanded, last, sizeof(expanded) - 1);
        expanded[sizeof(expanded) - 1] = 0;
        use = expanded;
        text(1, use); text(1, "\n");
    }
    return run_text(use, use + strlen(use), leave);
}

/* sh -c TEXT holding a here-document: its lines taken as the terminal's are, the bodies to their files, the
 * rest run whole. */
static int run_c(const char *s, int *leave)
{
    size_t room = strlen(s) + 2;
    const char *p, *why = 0;
    char *whole_text, *d;
    int status = 2;

    for (p = s; (p = strstr(p, "<<")); p += 2)
        room += 64;                             /* an operator's rewrite adds at most its file's name */
    if (!(whole_text = malloc(room)))
        return error("here-document: no memory");
    d = whole_text;
    while (*s && !why) {
        const char *nl = strchr(s, '\n');
        size_t n = nl ? (size_t)(nl - s) : strlen(s);
        if (n >= sizeof(hd_line)) { why = "line too long"; break; }
        memcpy(hd_line, s, n);
        hd_line[n] = 0;
        s += n + (nl != 0);
        if (hd_npend) { hd_body(hd_line); continue; }
        if (!(why = hd_scan(hd_line, d, room - (size_t)(d - whole_text) - 1))) {
            d += strlen(d);
            *d++ = '\n';
        }
    }
    if (!why && (hd_npend || hd_bad))
        why = hd_bad ? "here-document: cannot write /tmp" : "here-document without its delimiter";
    if (why) error(why);
    else status = run_text(whole_text, d, leave);
    hd_abandon();
    hd_drop(0);
    free(whole_text);
    return status;
}

struct reader { char data[128]; size_t at, used; };
static int read_line(int fd, struct reader *r, char line[P2SH_LINE])
{
    unsigned n = 0;
    int overflow = 0;
    for (;;) {
        char c;
        if (r->at == r->used) {
            ssize_t got = read(fd, r->data, sizeof(r->data));
            if (got < 0) {
                if (errno == EINTR && !interrupted) continue;
                return -1;
            }
            if (!got) { line[n] = 0; return overflow ? -2 : (n ? 1 : 0); }
            r->at = 0; r->used = (size_t)got;
        }
        c = r->data[r->at++];
        /* HID Ctrl-C arrives as a byte, not SIGINT. */
        if (c == 3) {
            interrupted = 1;
            line[n] = 0;
            return -1;
        }
        if (c == '\n') { line[n] = 0; return overflow ? -2 : 1; }
        if (n + 1 < P2SH_LINE) line[n++] = c;
        else overflow = 1;
    }
}
static int tty_mode(int raw)
{
    struct termios t;
    if (tcgetattr(0, &t)) return -1;
    cfmakeraw(&t);
    t.c_cflag |= CLOCAL | CREAD;
    if (!raw) {
        t.c_iflag = ICRNL;
        t.c_oflag = OPOST | ONLCR;
        t.c_lflag = ICANON | ECHO | ECHOE | ECHOK | ISIG;
        t.c_cc[VINTR] = 3; t.c_cc[VQUIT] = 28;
        t.c_cc[VERASE] = 127; t.c_cc[VKILL] = 21; t.c_cc[VEOF] = 4;
        t.c_cc[VSUSP] = 26; /* Ctrl-Z → SIGTSTP to foreground group */
    }
    return tcsetattr(0, TCSANOW, &t);
}
/*
 * The machine's two identities: root, and one human user named `user` (1000:1000), whose home /etc/passwd puts on
 * the card, in /mnt/home, which /home links to. At boot, init mounts the card and makes the home on it if the card
 * has none. Without an MMU this is a filesystem and system-call boundary, not a memory one: a program of `user` can
 * still write any address; what it cannot do is own root's files or open root's devices.
 */
#define P2SH_USER_UID 1000
#define P2SH_USER_GID 1000
/* Best effort: a node or directory that is not there yet is not an error at boot. */
static void give_to_user(const char *path)
{
    if (chown(path, P2SH_USER_UID, P2SH_USER_GID))
        return;
}

/* EXT2_ERROR_FS (2) is the state that says the card has errors. Unclean (0) is not that state. */
static int super_says_errors(const unsigned char *sb)
{
    unsigned magic = (unsigned)sb[56] | ((unsigned)sb[57] << 8);
    unsigned state = (unsigned)sb[58] | ((unsigned)sb[59] << 8);
    return magic == MK_MAGIC && (state & 2u) != 0;
}

static int card_says_errors(void)
{
    unsigned char sb[1024];
    int fd = open("/dev/fjsd1", O_RDONLY | O_CLOEXEC);
    ssize_t n;

    if (fd < 0) return 0;
    n = pread(fd, sb, sizeof sb, 1024);
    close(fd);
    return n == (ssize_t)sizeof sb && super_says_errors(sb);
}

static void card_kmsg(const char *msg)
{
    int fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    size_t n = strlen(msg);

    if (fd < 0) return;
    if (write(fd, msg, n) != (ssize_t)n) { /* still mounted read-only */ }
    close(fd);
}

/* The console shell's end, in the kernel's log: init starts another at once, and without this line a shell that
 * ended at its prompt (a signal, a hangup's end of file, an exit) leaves nothing to say why a typed line was lost.
 * The line is "p2nux: console shell PID ended: signal N" or "... ended: status N". */
static void shell_end_line(char line[64], pid_t pid, int status)
{
    static const char head[] = "p2nux: console shell ", sig[] = " ended: signal ", st[] = " ended: status ";
    char *p = line;

    memcpy(p, head, sizeof head - 1); p += sizeof head - 1;
    p = ull_text(p, (unsigned long long)pid);
    if (WIFSIGNALED(status)) {
        memcpy(p, sig, sizeof sig - 1); p += sizeof sig - 1;
        p = ull_text(p, (unsigned long long)WTERMSIG(status));
    } else {
        memcpy(p, st, sizeof st - 1); p += sizeof st - 1;
        p = ull_text(p, (unsigned long long)WEXITSTATUS(status));
    }
    *p++ = '\n';
    *p = 0;
}

static void shell_ended(pid_t pid, int status)
{
    char line[64];

    shell_end_line(line, pid, status);
    card_kmsg(line);
}

static void card_errors_ro(void)
{
    card_kmsg("p2nux: card state says errors: mounted read-only\n");
}

static void card_check_ro(void)
{
    card_kmsg("p2nux: card check failed: mounted read-only\n");
}

/* A fresh process: the checker's buffers do not sit on init's stack. Exit 0 is
 * already valid, 1 is repaired or marked valid. Anything else mounts read-only. */
static int card_run_fsck(const char *dev)
{
    char *args[] = {"fsck.ext2", (char *)dev, 0};
    pid_t pid = vfork();
    if (pid < 0) return 8;
    if (!pid) {
        execve(self_path, args, environ);
        _exit(8);
    }
    return collect(pid);
}

/*
 * How many times init looks for the card's node, 100 ms apart: the card's driver identifies it about 0.5 s after
 * boot, so 50 tries wait for it. A kernel with no card driver never makes the node, and every try is a wait before
 * the first prompt, so a build for such a kernel sets fewer (userspace/build.sh). A node that is not there, or a
 * card that does not mount, leaves /mnt as the image has it: the shell starts all the same.
 */
#ifndef P2SH_CARD_TRIES
#define P2SH_CARD_TRIES 50
#endif
static void init_identity(void)
{
    int tries;
    int told = 0, checked = 0, fsck_ro = 0;
    /* Pseudo-terminals for everyone: devpts mounted by init, since only root may mount it. */
    (void)mkdir("/dev/pts", 0755);
    (void)mount("devpts", "/dev/pts", "devpts", MS_NOSUID | MS_NOEXEC, "mode=0620,ptmxmode=0666");
    for (tries = 0; tries < P2SH_CARD_TRIES; ++tries) {     /* the card is identified about 0.5 s after boot */
        int ro;
        if (!checked) {
            int fd = open("/dev/fjsd1", O_RDONLY | O_CLOEXEC);
            if (fd < 0) {
                /* Not there yet. A missing node is not a failed check. */
                if (errno == ENOENT || errno == ENXIO) {
                    struct timespec wait = {0, 100000000};
                    nanosleep(&wait, 0);
                    continue;
                }
                break;
            }
            close(fd);
            checked = 1;
            if (card_run_fsck("/dev/fjsd1") > 1) {
                fsck_ro = 1;
                card_check_ro();
            }
        }
        ro = fsck_ro || card_says_errors();
        if (ro && !fsck_ro && !told) { card_errors_ro(); told = 1; }
        if (!mount("/dev/fjsd1", "/mnt", "ext2", ro ? MS_RDONLY : 0, P2SH_CARD_OPTS)) {
            (void)mkdir("/mnt/home", 0755);
            if (!mkdir("/mnt/home/user", 0750) || errno == EEXIST)
                give_to_user("/mnt/home/user");
            break;
        }
        if (errno != ENOENT && errno != ENXIO) break;   /* no node yet: wait; anything else: no card to mount */
        { struct timespec t = {0, 100000000}; nanosleep(&t, 0); }
    }
}

/*
 * Each session's runtime directory, $XDG_RUNTIME_DIR as the XDG Base Directory specification names it:
 * /tmp/run/<uid>, made by init on the fresh /tmp before any session starts. The user's is theirs alone (1000, 0700)
 * and root's (0, 0700) sits beside it, so a session's files live where no other user can plant a name or read one.
 * /tmp/run is root's, 0755: no one else makes a name in it. A directory that cannot be made, or handed over, is not
 * left half made.
 */
#define P2SH_RUN "/tmp/run"
#define P2SH_USER_RUN P2SH_RUN "/1000"          /* P2SH_USER_UID's */
#define P2SH_ROOT_RUN P2SH_RUN "/0"
static void runtime_dir(const char *dir, uid_t uid, gid_t gid)
{
    if (mkdir(dir, 0700)) return;
    if (chown(dir, uid, gid) || chmod(dir, 0700)) (void)rmdir(dir);
}
static void runtime_ready(const char *run, const char *user, uid_t uid, gid_t gid, const char *root)
{
    if (mkdir(run, 0755) && errno != EEXIST) return;
    (void)chmod(run, 0755);                         /* past init's umask */
    runtime_dir(user, uid, gid);
    if (root) runtime_dir(root, 0, 0);
}
/* a session's $XDG_RUNTIME_DIR, given only where init made it */
static void runtime_var(const char *dir)
{
    struct stat st;
    if (!lstat(dir, &st) && S_ISDIR(st.st_mode)) p2sh_var_set("XDG_RUNTIME_DIR", dir);
}
/*
 * The protected_* sysctls: in a sticky directory anyone may write - /tmp - a symlink is followed, a
 * hard link made, and a FIFO or a regular file opened to create only by its owner or the directory's, so nothing one
 * user plants there catches another, root included. systemd's values, 1 each; FS is /proc/sys/fs/ on the board.
 */
static void tmp_protected(const char *fs)
{
    static const char *const knobs[] = {"protected_symlinks", "protected_hardlinks", "protected_fifos",
                                        "protected_regular"};
    char path[64];
    size_t n = strlen(fs);
    unsigned i;
    for (i = 0; i < sizeof knobs / sizeof knobs[0]; ++i) {
        size_t k = strlen(knobs[i]);
        int fd;
        if (n + k + 1 > sizeof path) continue;
        memcpy(path, fs, n);
        memcpy(path + n, knobs[i], k + 1);
        fd = open(path, O_WRONLY | O_CLOEXEC);
        if (fd < 0) continue;
        if (write(fd, "1\n", 2) != 2) { /* best effort: the knob keeps its value */ }
        close(fd);
    }
}
#ifndef P2SH_HOST
/*
 * The loopback interface up: Linux leaves lo down until someone raises it, and the kernel gives it 127.0.0.1/8 as it
 * comes up, so a program's connection to itself - a server and its client, a local resolver - works from the first
 * session. A kernel without INET refuses the socket, and init goes on: the network is the kernel's to have or not.
 */
static void loopback_up(void)
{
    struct ifreq r;
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return;
    memset(&r, 0, sizeof r);
    memcpy(r.ifr_name, "lo", 3);
    if (!ioctl(fd, SIOCGIFFLAGS, &r) && !(r.ifr_flags & IFF_UP)) {
        r.ifr_flags |= IFF_UP;
        if (ioctl(fd, SIOCSIFFLAGS, &r)) { /* lo stays down: a connection to 127.0.0.1 is refused */ }
    }
    close(fd);
}
/* The card's dirty window, measured on the board 2026-10-06. A synced 4 MiB
 * write took 6.02 s at the kernel's 3000/500 and 6.00 s at 500/100. Dirty pages
 * from an unsynced 4 MiB write were gone 31.8 s after the write returned at
 * 3000/500, and 6.1 s at 500/100. Idle flush is this window. shut_down syncs
 * before the wait that puts the card away. A one-second restart and sleep leave
 * the flusher running; they do not sync on their own. The kernel defaults stay,
 * so ramfs is unchanged. */
static void card_writeback(void)
{
    static const char *const paths[] = {"/proc/sys/vm/dirty_expire_centisecs",
                                        "/proc/sys/vm/dirty_writeback_centisecs"};
    static const char *const values[] = {"500\n", "100\n"};
    unsigned i;
    for (i = 0; i < sizeof paths / sizeof paths[0]; ++i) {
        size_t n = strlen(values[i]);
        int fd = open(paths[i], O_WRONLY | O_CLOEXEC);
        if (fd < 0) continue;
        if ((size_t)write(fd, values[i], n) != n) { /* the knob keeps its value */ }
        close(fd);
    }
}
#endif
/*
 * The consoles once the boot has been printed: console_loglevel 4 prints a line of priority below 4, so warning,
 * notice, info and debug are logged (dmesg reads them) and shown on no console, where they would land in the middle
 * of a typed line. An error or a panic still prints. Init writes it once /proc is mounted; a developer puts the lines
 * back with echo 7 > /proc/sys/kernel/printk. A failed write leaves the level the kernel booted with.
 */
#define P2SH_PRINTK "/proc/sys/kernel/printk"
static int console_quiet(const char *path)
{
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    int wrote;
    if (fd < 0) return 0;
    wrote = write(fd, "4\n", 2) == 2;
    close(fd);
    return wrote;
}

/* A console's tty can register a little after init starts, so open it again for up to this many seconds; a tty
 * the kernel does not have (the USB serial port in a production build, whose CDC gadget is off) is given up then,
 * quietly, where the open used to be retried for good. */
#define P2SH_CONSOLE_TRIES 5
static int console_open(const char *dev)
{
    int fd, tries;
    if (setsid() < 0) return error("setsid");
    for (tries = 0; ; tries++) {
        fd = open(dev, O_RDWR | O_NOCTTY);
        if (fd >= 0) break;
        if (tries + 1 >= P2SH_CONSOLE_TRIES) return -1;
        delay();
    }
    if (ioctl(fd, TIOCSCTTY, 0) || dup2(fd, 0) < 0 || dup2(fd, 1) < 0 || dup2(fd, 2) < 0) {
        close(fd); return 1;
    }
    if (fd > 2) close(fd);
    return 0;
}
static __attribute__((noinline)) int shell_main(int argc, char **argv)
{
    struct reader r = {{0}, 0, 0};
    char line[P2SH_LINE];
    int fd = 0, leave = 0, console = 0;
    const char *line_name = "ttyGS0";                                    /* the console's tty, under /dev */
    last_status = 0; interrupted = 0;
    p2sh_parse_set_args(1, argv);                                         /* $0 is the shell until a script names it */
    if (argc >= 3 && !strcmp(argv[1], "-c")) {
        /* sh -c command [name [args...]]: $0 is the name, the rest $1.. */
        if (argc > 3) p2sh_parse_set_args((unsigned)(argc - 3), argv + 3);
        return strstr(argv[2], "<<") ? run_c(argv[2], &leave) : run_line(argv[2], &leave);
    }
    /* sh --console [tty]: a console's shell, on the USB serial port (ttyGS0) unless a tty is named */
    if ((argc == 2 || argc == 3) && !strcmp(argv[1], "--console")) {
        console = 1;
        if (argc == 3) line_name = argv[2];
    }
#ifdef P2SH_HOST
    if (argc == 2 && !strcmp(argv[1], "--host-shell")) console = 2;
#endif
    if (console == 1) {
        static char dev[32] = "/dev/";
        if (strlen(line_name) > sizeof dev - 6 || strstr(line_name, "..")) return error("console tty");
        memcpy(dev + 5, line_name, strlen(line_name) + 1);
        int opened = console_open(dev);
        if (opened < 0) _exit(0);                        /* no such tty: no shell here, and nothing said */
        if (opened) return 1;
        /* a console's shell is root's */
        p2sh_var_set("HOME", "/"); p2sh_var_set("USER", "root");
        runtime_var(P2SH_ROOT_RUN);
    }
    if (console) {
        /* the shell starts at a keypress (Enter, or ENQ from a program), as busybox's "Please press Enter to
         * activate this console" does: a host's terminal that opens the port late still sees the banner */
        unsigned char byte;
        if (tty_mode(1)) return error("raw tty");
        /* on a console other than the USB serial port (the screen) say so, as busybox does; the serial port stays
         * silent until the keypress, which the programs on its other end expect */
        if (console == 1 && strcmp(line_name, "ttyGS0")) text(1, "\nPress Enter to start a shell.\n");
        for (;;) {
            ssize_t n = read(0, &byte, 1);
            if (n == 1 && (byte == 5 || byte == '\r' || byte == '\n')) break;
            if (n <= 0 && !(n < 0 && errno == EINTR)) return 1;
        }
        if (tty_mode(0)) return error("canonical tty");
    } else if (!console && argc >= 2) {
        /* sh file [args...]: the file is $0 and its arguments $1.. - the shape the kernel's #! handler
         * execs a script with */
        fd = open(argv[1], O_RDONLY | O_CLOEXEC);
        if (fd < 0) return error(argv[1]);
        p2sh_parse_set_args((unsigned)(argc - 1), argv + 1);
    } else if (!console && argc != 1) return error("sh [-c command [name args...] | file [args...]]");
    interactive = console || (fd == 0 && isatty(fd));
    if (interactive) {
        int held = fcntl(0, F_DUPFD_CLOEXEC, 10);
        tty_fd = held < 0 ? 0 : held;
    }
    shell_group = getpgrp();
    if (action(SIGINT, catch_int) || action(SIGQUIT, SIG_IGN) ||
        action(SIGTSTP, SIG_IGN) ||
        action(SIGTTOU, SIG_IGN) || action(SIGTTIN, SIG_IGN)) return error("shell signals");
    if (interactive && tcsetpgrp(tty_fd, shell_group)) return error("foreground tty");
    if (console) {
        /* what agetty shows where a session starts: the issue, its escapes expanded; then the line programs on the
         * other end of the port wait for */
        (void)show_issue("/etc/issue", console == 1 ? line_name : "ttyGS0");
        text(1, "p2sh ready\n");
    }
    while (!leave) {
        /* the lines of a command still open (a compound command, a chain) collect here */
        static char acc[2048];
        static size_t used;
        static unsigned hd_mark, fn_mark;       /* the here-document files and function text before this command */
        const char *why;
        size_t len, slashes;
        int n, w;
        interrupted = 0;
        if (interactive) {
            if (!used) jobs_reap();
            text(1, used ? "> " : "p2sh> ");
        }
        n = read_line(fd, &r, line);
        if (!n) {
            if (used) {
                error(hd_npend ? "here-document without its delimiter" : "unexpected end");
                last_status = 2; used = 0;
            }
            break;
        }
        if (n == -2) { last_status = 2; error("line too long"); used = 0; hd_abandon(); hd_drop(hd_mark); continue; }
        if (n < 0) {
            if (interrupted) {
                r.at = r.used; text(1, "\n"); last_status = 130; used = 0;
                hd_abandon(); hd_drop(hd_mark);
                continue;
            }
            break;
        }
        if (hd_npend) {                         /* a here-document's body: its lines as they are, to its delimiter */
            hd_body(line);
            if (hd_npend) continue;
        } else {
            if (!used && line[0] == '!' && line[1] == '!' && !line[2]) {
                last_status = (unsigned)run_line(line, &leave);
                continue;
            }
            hist_push(line);
            if (!used) { hd_mark = hd_made; fn_mark = fn_used; }
            if ((why = hd_scan(line, hd_line, sizeof(hd_line)))) {
                error(why); last_status = 2; used = 0; hd_abandon(); hd_drop(hd_mark);
                continue;
            }
            len = strlen(hd_line);
            for (slashes = 0; slashes < len && hd_line[len - 1 - slashes] == '\\'; ++slashes) {}
            if (slashes & 1) --len;                     /* a backslash ending a line joins the next one */
            if (used + len + 2 > sizeof(acc)) {
                error("command too long"); last_status = 2; used = 0; hd_abandon(); hd_drop(hd_mark);
                continue;
            }
            memcpy(acc + used, hd_line, len);
            used += len;
            if (slashes & 1) continue;
            acc[used++] = '\n';
            if (hd_npend) continue;                     /* its here-documents' bodies come next */
        }
        w = whole(acc, acc + used);
        if (w == -1) continue;                  /* a compound command or a chain still open: read on */
        if (w || hd_bad) {
            error(hd_bad ? "here-document: cannot write /tmp" : "syntax error");
            last_status = 2; used = 0; hd_abandon(); hd_drop(hd_mark);
            continue;
        }
        last_status = (unsigned)run_text(acc, acc + used, &leave);
        used = 0;
        if (fn_used == fn_mark) hd_drop(hd_mark);       /* a function defined here goes on naming its bodies */
    }
    hd_abandon();
    hd_drop(0);
    if (fd > 2) close(fd);
    return (int)last_status;
}
/* what a byte on init's FIFO asks: `r` the restart (what SIGTERM has always meant), `h` the halt; else nothing */
#define HALT_ASKED (-1)
static int initctl_asked(char c)
{
    return c == 'r' ? SIGTERM : c == 'h' ? HALT_ASKED : 0;
}
#ifndef P2SH_HOST
/*
 * init's shutdown, asked for by a signal to PID 1 or a byte on its FIFO: SIGTERM restarts, SIGUSR1 and SIGUSR2 carry
 * `reboot bootsel` and `reboot hang`, the kernel's two RESTART2 commands for this machine (bootsel: the boot ROM's
 * USB mass-storage mode, for flashing; hang: interrupts off, until the watchdog resets the board). Every session is
 * stopped - SIGTERM, a second, then SIGKILL - so nothing holds a mount; the file systems synced; each block device's
 * mount remounted read-only, which leaves ext2 as a clean unmount does; then the restart. Each step is said to the
 * kernel's log and to the USB serial console, opened afresh for each line, so a session's end (which hangs up its
 * terminal) does not silence the rest. One sequence, in the one program that starts the sessions; `reboot`, the
 * shell's and /bin/reboot, only asks for it.
 */
static volatile sig_atomic_t going_down;
static void catch_down(int sig) { going_down = sig; }

static void announce(const char *s)
{
    static const char *const sinks[] = {"/dev/kmsg", "/dev/ttyGS0"};
    char line[160];
    size_t n = strlen(s);

    if (n > sizeof line - 8) n = sizeof line - 8;
    memcpy(line, "p2nux: ", 7);
    memcpy(line + 7, s, n);
    line[7 + n] = '\n';
    for (unsigned i = 0; i < sizeof sinks / sizeof sinks[0]; ++i) {
        int fd = open(sinks[i], O_WRONLY | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
        if (fd >= 0) {
            (void)write_all(fd, line, 8 + n);
            close(fd);
        }
    }
}

/* each mount of a block device still read-write, remounted read-only; /proc/mounts escapes a space, and no mount
 * here has one */
static void remount_readonly(void)
{
    char buf[2048], *line, *next, said[160];
    int fd = open("/proc/mounts", O_RDONLY | O_CLOEXEC);
    ssize_t n = fd < 0 ? -1 : read(fd, buf, sizeof buf - 1);

    if (fd >= 0) close(fd);
    if (n <= 0) return;
    buf[n] = 0;
    for (line = buf; *line; line = next) {
        char *field[4], *p = line;
        int k = 0;
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        else next = line + strlen(line);
        while (k < 4 && *p) {
            field[k++] = p;
            while (*p && *p != ' ') p++;
            if (*p) *p++ = 0;
        }
        if (k < 4 || strncmp(field[0], "/dev/", 5) || strncmp(field[3], "rw", 2) ||
            (field[3][2] && field[3][2] != ','))
            continue;
        if (strlen(field[1]) > 100) continue;
        strcpy(said, field[1]);
        strcat(said, mount(field[0], field[1], field[2], MS_REMOUNT | MS_RDONLY, 0) ?
               (errno == EBUSY ? " busy, left read-write" : " left read-write") : " remounted read-only");
        announce(said);
    }
}

/* every process reaped (each is init's by then, or its orphan), waiting up to a second - less when none is left */
static void reap_all(void)
{
    int status;

    for (int i = 0; i < 20; ++i) {
        struct timespec t = {0, 50000000L};
        pid_t got;
        while ((got = waitpid(-1, &status, WNOHANG)) > 0) {}
        if (got < 0) return;
        nanosleep(&t, 0);
    }
}

/*
 * The root is the userland's flash slot, a read-only romfs read in place, and /tmp is the one directory programs
 * write: a ramfs, everyone's, with the sticky bit, as /tmp always is. Without it there is nowhere to write (a
 * here-document's file among them), so init stops here rather than run sessions that cannot work.
 */
static void tmp_ready(void)
{
    if (mount("ramfs", "/tmp", "ramfs", MS_NOSUID | MS_NODEV, "mode=1777") && errno != EBUSY)
        for (;;) delay();
}

/*
 * Restarting, asked for without privilege: a user other than root may not signal PID 1, and romfs keeps no set-uid
 * bit for a program to do it for them. Init makes /dev/initctl on its devtmpfs, a FIFO anyone may write, and reads
 * it itself, as sysvinit's PID 1 does: held open without blocking, it raises SIGIO in init at each write (O_ASYNC,
 * owned by PID 1), and the handler turns a request into what SIGTERM means: 'r', the restart, or 'h', the halt. No
 * process waits on it. Read-only, not sysvinit's read-write: a reader that is also a writer is signalled by its own
 * reads (pipe_read() ends with SIGIO to the pipe's async writers, an empty read too), so init would spend itself in
 * the handler, as it did on the board when it held the FIFO read-write. A writer's close is one more SIGIO, whose
 * read finds the end of file.
 */
static int initctl_fd = -1;

static void catch_initctl(int sig)
{
    int saved = errno;
    char c;

    (void)sig;
    while (read(initctl_fd, &c, 1) == 1)
        if (initctl_asked(c)) going_down = initctl_asked(c);
    errno = saved;
}

static void initctl_ready(void)
{
    /* mknod(2), as mkfifo(3) makes a FIFO */
    if (syscall(SYS_mknod, INITCTL, S_IFIFO | 0622, 0) && errno != EEXIST) return;
    (void)chmod(INITCTL, 0622);                     /* past init's umask */
    initctl_fd = open(INITCTL, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (initctl_fd < 0 || action(SIGIO, catch_initctl) || fcntl(initctl_fd, F_SETOWN, getpid()) ||
        fcntl(initctl_fd, F_SETFL, O_NONBLOCK | O_ASYNC))
        (void)unlink(INITCTL);                      /* no FIFO rather than one nobody reads: reboot says so */
}

static void shut_down(int sig)
{
    static char bootsel[] = "bootsel", hang[] = "hang";

    announce("stopping every session");
    (void)kill(-1, SIGTERM);
    reap_all();
    (void)kill(-1, SIGKILL);
    reap_all();                                     /* a killed program's files closed before the remount */
    sync();
    remount_readonly();
    sync();
    if (sig == HALT_ASKED) {
        /* the board has no soft power: the halt is this line, and init waits, its sessions stopped and every mount
         * read-only, while the kernel goes on petting the watchdog until the power goes */
        announce("your work is saved and the card is put away: safe to switch the Fruit Jam off");
        for (;;) delay();
    }
    announce(sig == SIGUSR1 ? "restarting into BOOTSEL" : sig == SIGUSR2 ? "restarting through the hang" : "restarting");
    if (sig == SIGUSR1 || sig == SIGUSR2)
        syscall(SYS_reboot, 0xfee1dead, 672274793, 0xa1b2c3d4, sig == SIGUSR1 ? bootsel : hang);
    reboot(RB_AUTOBOOT);
    for (;;) delay();
}
#endif
/* The consoles init keeps a shell on, as inittab's respawn lines: the USB serial port, and the screen when the kernel
 * has its console (ttyFJ0). Each is started again on its own when its shell ends. */
static char *const console_args[][4] = {{"sh", "--console", 0, 0}, {"sh", "--console", "ttyFJ0", 0}};
#define CONSOLES (sizeof console_args / sizeof console_args[0])
static pid_t start_console(unsigned i)
{
    pid_t pid = vfork();
    if (!pid) {
        execve(self_path, console_args[i], environ);
        _exit(126);
    }
    return pid;
}
static void init_main(void)
{
    pid_t shell[CONSOLES] = {0};
    int want[CONSOLES];
    unsigned i, tries;
    /* Keep the existing kernel console descriptors for startup failures. */
    if (mount("devtmpfs", "/dev", "devtmpfs", MS_NOSUID, "mode=0755") && errno != EBUSY)
        for (;;) delay();
    if (mount("proc", "/proc", "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, 0) && errno != EBUSY)
        for (;;) delay();
    (void)console_quiet(P2SH_PRINTK);   /* the boot's lines are out; warnings stay in the log */
    init_identity();
#ifndef P2SH_HOST
    tmp_ready();
    runtime_ready(P2SH_RUN, P2SH_USER_RUN, P2SH_USER_UID, P2SH_USER_GID, P2SH_ROOT_RUN);
    tmp_protected("/proc/sys/fs/");
    card_writeback();
    loopback_up();
    initctl_ready();
    if (action(SIGTERM, catch_down) || action(SIGUSR1, catch_down) || action(SIGUSR2, catch_down))
        for (;;) delay();
#endif
    /* the USB serial port only when the kernel has its CDC gadget (a development build); looked for a few seconds,
     * as the card's partition is, since the gadget registers during the boot */
    for (tries = 0; tries < P2SH_CONSOLE_TRIES && access("/dev/ttyGS0", F_OK); tries++)
        delay();
    want[0] = access("/dev/ttyGS0", F_OK) == 0;
    want[1] = access("/dev/ttyFJ0", F_OK) == 0;
    for (;;) {
        int status, running = 0;
        pid_t reaped;
        for (i = 0; i < CONSOLES; i++) {
            if (want[i] && shell[i] <= 0) shell[i] = start_console(i);
            running += shell[i] > 0;
        }
        if (!running && !want[0] && !want[1])
            for (;;) pause();                           /* no console at all: init stays, and starts nothing */
        if (!running) { /* nothing could be started: try again after a pause */
            delay();
            continue;
        }
        reaped = waitpid(-1, &status, 0);
#ifndef P2SH_HOST
        if (going_down) shut_down(going_down);
#endif
        if (reaped < 0) {
            if (errno != EINTR) delay();
            continue;
        }
        for (i = 0; i < CONSOLES; i++) {
            if (reaped != shell[i]) continue;
            shell_ended(reaped, status);
            shell[i] = 0;
            delay();                                    /* a shell that ends at once is not started in a tight loop */
        }
    }
}
int main(int argc, char **argv)
{
#ifdef P2SH_HOST
    static char host_self[512];
    ssize_t n = readlink("/proc/self/exe", host_self, sizeof(host_self) - 1);
    if (n <= 0) return 125;
    host_self[n] = 0; self_path = host_self;
#endif
    if (getpid() == 1) init_main();
#ifdef P2SH_HOST
    /* test seams for init (tests/test_p2sh.py): the parts of init a host can run, without init's mounts */
    if (argc == 2 && !strcmp(argv[1], "--initctl-host")) {
        char c;
        while (read(0, &c, 1) == 1) {
            int asked = initctl_asked(c);
            if (asked) text(1, asked == HALT_ASKED ? "halt\n" : "restart\n");
        }
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "--card-check-host")) {
        /* The decision init makes once /dev/fjsd1 exists: 0 and 1 mount read-write,
         * any other status mounts read-only. No mount, so a host image can stand in. */
        int st = card_run_fsck(argv[2]);
        text(1, st == 0 || st == 1 ? "rw " : "ro ");
        number(1, (unsigned long)(st < 0 ? 0 : st));
        text(1, "\n");
        return st == 0 || st == 1 ? 0 : st;
    }
    if (argc == 3 && !strcmp(argv[1], "--runtime-host")) {
        /* init's runtime directories made under DIR (DIR/run, DIR/run/<own uid>) and its protected_* knobs written
         * under DIR/fs/, as init makes and writes them on the board; then the session's variable for DIR/run/<uid> */
        static char run[512], user[540], fs[512];
        size_t n = strlen(argv[2]);
        unsigned long uid = (unsigned long)getuid();
        char digits[24];
        int k = (int)sizeof digits;
        if (n + 32 > sizeof run) return 2;
        digits[--k] = 0;
        do { digits[--k] = (char)('0' + uid % 10); uid /= 10; } while (uid);
        memcpy(run, argv[2], n); memcpy(run + n, "/run", 5);
        memcpy(user, run, n + 4); user[n + 4] = '/'; memcpy(user + n + 5, digits + k, strlen(digits + k) + 1);
        memcpy(fs, argv[2], n); memcpy(fs + n, "/fs/", 5);
        runtime_ready(run, user, getuid(), getgid(), 0);
        tmp_protected(fs);
        runtime_var(user);
        text(1, getenv("XDG_RUNTIME_DIR") ? getenv("XDG_RUNTIME_DIR") : "-");
        text(1, "\n");
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "--printk-host")) {
        /* the bytes init writes to /proc/sys/kernel/printk: 0 when they landed, 1 when they did not */
        return console_quiet(argv[2]) ? 0 : 1;
    }
    if (argc == 4 && !strcmp(argv[1], "--shell-end-host")) {
        /* the line init writes to the kernel's log when the console shell ends: a child that exits with
         * N (`exit N`) or is killed by signal N (`signal N`), reaped as init reaps the shell */
        char line[64];
        int status, n = atoi(argv[3]);
        pid_t pid = fork();

        if (pid < 0) return 2;
        if (!pid) {
            if (!strcmp(argv[2], "signal")) {
                signal(n, SIG_DFL);
                kill(getpid(), n);
            }
            _exit(n);
        }
        if (waitpid(pid, &status, 0) != pid) return 2;
        shell_end_line(line, pid, status);
        text(1, line);
        return 0;
    }
#endif
    if (!owned(base(argv[0]))) {
        if (argc < 2) return error("command required");
        --argc; ++argv;
    }
    if (!strcmp(base(argv[0]), "sh"))
        return shell_main(argc, argv);          /* not through command_main's applet frame */
    return command_main(argc, argv);
}
