// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* The thin calls: each one system call, its result through ret(). */
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/sysinfo.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "sys.h"

ssize_t read(int fd, void *buf, size_t n) { return ret(sys3(__NR_read, fd, buf, n)); }
ssize_t write(int fd, const void *buf, size_t n) { return ret(sys3(__NR_write, fd, buf, n)); }
int close(int fd) { return ret(sys3(__NR_close, fd, 0, 0)); }
int dup2(int from, int to) { return ret(sys3(__NR_dup2, from, to, 0)); }
int pipe(int fds[2]) { return ret(sys3(__NR_pipe2, fds, 0, 0)); }
int access(const char *path, int mode) { return ret(sys3(__NR_access, path, mode, 0)); }
int chdir(const char *path) { return ret(sys3(__NR_chdir, path, 0, 0)); }
int link(const char *from, const char *to) { return ret(sys3(__NR_link, from, to, 0)); }
int symlink(const char *target, const char *path) { return ret(sys3(__NR_symlink, target, path, 0)); }
ssize_t readlink(const char *restrict path, char *restrict buf, size_t n)
{
    return ret(sys3(__NR_readlink, path, buf, n));
}
int unlink(const char *path) { return ret(sys3(__NR_unlink, path, 0, 0)); }
int rmdir(const char *path) { return ret(sys3(__NR_rmdir, path, 0, 0)); }
int mkdir(const char *path, mode_t mode) { return ret(sys3(__NR_mkdir, path, mode, 0)); }
int chmod(const char *path, mode_t mode) { return ret(sys3(__NR_chmod, path, mode, 0)); }
int chown(const char *path, uid_t uid, gid_t gid) { return ret(sys3(__NR_chown32, path, uid, gid)); }
int lchown(const char *path, uid_t uid, gid_t gid) { return ret(sys3(__NR_lchown32, path, uid, gid)); }
int rename(const char *from, const char *to) { return ret(sys3(__NR_rename, from, to, 0)); }
int stat(const char *restrict path, struct stat *restrict st) { return ret(sys3(__NR_stat64, path, st, 0)); }
int lstat(const char *restrict path, struct stat *restrict st) { return ret(sys3(__NR_lstat64, path, st, 0)); }
int fstat(int fd, struct stat *st) { return ret(sys3(__NR_fstat64, fd, st, 0)); }
int utimensat(int dirfd, const char *path, const struct timespec times[2], int flags)
{
    return ret(sys4(__NR_utimensat, dirfd, path, times, flags));
}
int statfs(const char *path, struct statfs *s) { return ret(sys3(__NR_statfs64, path, sizeof *s, s)); }
int fstatfs(int fd, struct statfs *s) { return ret(sys3(__NR_fstatfs64, fd, sizeof *s, s)); }
int fsync(int fd) { return ret(sys3(__NR_fsync, fd, 0, 0)); }
void sync(void) { sys3(__NR_sync, 0, 0, 0); }
pid_t getpid(void) { return (pid_t)sys3(__NR_getpid, 0, 0, 0); }
pid_t getpgrp(void) { return (pid_t)sys3(__NR_getpgrp, 0, 0, 0); }
int setpgid(pid_t pid, pid_t group) { return ret(sys3(__NR_setpgid, pid, group, 0)); }
pid_t setsid(void) { return ret(sys3(__NR_setsid, 0, 0, 0)); }
uid_t getuid(void) { return (uid_t)sys3(__NR_getuid32, 0, 0, 0); }
uid_t geteuid(void) { return (uid_t)sys3(__NR_geteuid32, 0, 0, 0); }
gid_t getgid(void) { return (gid_t)sys3(__NR_getgid32, 0, 0, 0); }
gid_t getegid(void) { return (gid_t)sys3(__NR_getegid32, 0, 0, 0); }
int kill(pid_t pid, int sig) { return ret(sys3(__NR_kill, pid, sig, 0)); }
int raise(int sig) { return kill(getpid(), sig); }
int execve(const char *path, char *const argv[], char *const envp[])
{
    return ret(sys3(__NR_execve, path, argv, envp));
}
_Noreturn void _exit(int status)
{
    for (;;)
        sys3(__NR_exit_group, status, 0, 0);
}
int pause(void) { return ret(sys3(__NR_pause, 0, 0, 0)); }
pid_t waitpid(pid_t pid, int *status, int options) { return ret(sys4(__NR_wait4, pid, status, options, 0)); }
int socket(int family, int type, int protocol) { return ret(sys3(__NR_socket, family, type, protocol)); }
int poll(struct pollfd *fds, nfds_t n, int timeout_ms) { return ret(sys3(__NR_poll, fds, n, timeout_ms)); }
int sysinfo(struct sysinfo *info) { return ret(sys3(__NR_sysinfo, info, 0, 0)); }
int uname(struct utsname *u) { return ret(sys3(__NR_uname, u, 0, 0)); }
int mount(const char *source, const char *target, const char *type, unsigned long flags, const void *data)
{
    return ret(sys6(__NR_mount, (long)source, (long)target, (long)type, (long)flags, (long)data, 0));
}
int umount(const char *target) { return umount2(target, 0); }
int umount2(const char *target, int flags) { return ret(sys3(__NR_umount2, target, flags, 0)); }
int reboot(int cmd)
{
    return ret(sys4(__NR_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2, cmd, 0));
}
void *mmap(void *addr, size_t n, int prot, int flags, int fd, off_t off)
{
    long r;

    if (off & 4095) {
        errno = EINVAL;
        return MAP_FAILED;
    }
    r = sys6(__NR_mmap2, (long)addr, (long)n, prot, flags, fd, (long)(off >> 12));
    return (void *)ret(r);
}
int munmap(void *addr, size_t n) { return ret(sys3(__NR_munmap, addr, n, 0)); }

/* Large files on a 32-bit machine: O_LARGEFILE on every open, the offsets as 64-bit pairs */
int open(const char *path, int flags, ...)
{
    unsigned mode = 0;

    if (flags & (O_CREAT | __O_TMPFILE)) {
        va_list ap;

        va_start(ap, flags);
        mode = va_arg(ap, unsigned);
        va_end(ap);
    }
    return ret(sys3(__NR_open, path, flags | O_LARGEFILE, mode));
}
int fcntl(int fd, int cmd, ...)
{
    long arg;
    va_list ap;

    va_start(ap, cmd);
    arg = va_arg(ap, long);             /* every command's argument is one word, or none */
    va_end(ap);
    return ret(sys3(__NR_fcntl64, fd, cmd, arg));
}
int ioctl(int fd, unsigned long request, ...)
{
    void *arg;
    va_list ap;

    va_start(ap, request);
    arg = va_arg(ap, void *);
    va_end(ap);
    return ret(sys3(__NR_ioctl, fd, request, arg));
}
ssize_t pread64(int fd, void *buf, size_t n, off64_t off)
{
    return ret(sys6(__NR_pread64, fd, (long)buf, (long)n, 0, LO(off), HI(off)));
}
ssize_t pwrite64(int fd, const void *buf, size_t n, off64_t off)
{
    return ret(sys6(__NR_pwrite64, fd, (long)buf, (long)n, 0, LO(off), HI(off)));
}
ssize_t pread(int fd, void *buf, size_t n, off_t off) { return pread64(fd, buf, n, off); }
ssize_t pwrite(int fd, const void *buf, size_t n, off_t off) { return pwrite64(fd, buf, n, off); }
off_t lseek(int fd, off_t off, int whence)
{
    long long at;
    long r = sys6(__NR__llseek, fd, HI(off), LO(off), (long)&at, whence, 0);

    return ret(r) < 0 ? -1 : at;
}
int ftruncate(int fd, off_t len) { return ret(sys4(__NR_ftruncate64, fd, 0, LO(len), HI(len))); }
char *getcwd(char *buf, size_t n)
{
    return ret(sys3(__NR_getcwd, buf, n, 0)) < 0 ? 0 : buf;
}

int clock_gettime(clockid_t clock, struct timespec *t) { return ret(sys3(__NR_clock_gettime64, clock, t, 0)); }
int clock_settime(clockid_t clock, const struct timespec *t)
{
    return ret(sys3(__NR_clock_settime64, clock, t, 0));
}
/* POSIX has clock_nanosleep return the error itself, not set errno */
int clock_nanosleep(clockid_t clock, int flags, const struct timespec *t, struct timespec *rest)
{
    return (int)-sys4(__NR_clock_nanosleep_time64, clock, flags, t, rest);
}
int nanosleep(const struct timespec *t, struct timespec *rest)
{
    int e = clock_nanosleep(CLOCK_REALTIME, 0, t, rest);

    if (e) {
        errno = e;
        return -1;
    }
    return 0;
}
time_t time(time_t *t)
{
    struct timespec now;
    time_t s = clock_gettime(CLOCK_REALTIME, &now) ? (time_t)-1 : now.tv_sec;

    if (t)
        *t = s;
    return s;
}

/* the 64-bit mask in, the 64-bit mask out: sigset_t is the kernel's */
int sigaction(int sig, const struct sigaction *restrict act, struct sigaction *restrict old)
{
    return ret(sys4(__NR_rt_sigaction, sig, act, old, sizeof(sigset_t)));
}
int sigprocmask(int how, const sigset_t *restrict set, sigset_t *restrict old)
{
    return ret(sys4(__NR_rt_sigprocmask, how, set, old, sizeof(sigset_t)));
}
