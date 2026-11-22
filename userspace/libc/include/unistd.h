/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/* The POSIX calls on files, processes and the terminal's group. */
#ifndef P2_UNISTD_H
#define P2_UNISTD_H
#include <sys/types.h>
#define STDIN_FILENO  0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2
#define F_OK 0
#define X_OK 1
#define W_OK 2
#define R_OK 4
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
ssize_t read(int fd, void *buf, size_t n);
ssize_t write(int fd, const void *buf, size_t n);
ssize_t pread(int fd, void *buf, size_t n, off_t off);
ssize_t pwrite(int fd, const void *buf, size_t n, off_t off);
ssize_t pread64(int fd, void *buf, size_t n, off64_t off);
ssize_t pwrite64(int fd, const void *buf, size_t n, off64_t off);
off_t lseek(int fd, off_t off, int whence);
int close(int fd);
int dup2(int from, int to);
int pipe(int fds[2]);
int access(const char *path, int mode);
int chdir(const char *path);
char *getcwd(char *buf, size_t n);
int link(const char *from, const char *to);
int symlink(const char *target, const char *path);
ssize_t readlink(const char *restrict path, char *restrict buf, size_t n);
int unlink(const char *path);
int rmdir(const char *path);
int chown(const char *path, uid_t uid, gid_t gid);
int lchown(const char *path, uid_t uid, gid_t gid);
int fsync(int fd);
int ftruncate(int fd, off_t len);
void sync(void);
int isatty(int fd);
pid_t getpid(void);
pid_t getpgrp(void);
int setpgid(pid_t pid, pid_t group);
pid_t setsid(void);
uid_t getuid(void);
uid_t geteuid(void);
gid_t getgid(void);
gid_t getegid(void);
pid_t tcgetpgrp(int fd);
int tcsetpgrp(int fd, pid_t group);
pid_t vfork(void);
int execve(const char *path, char *const argv[], char *const envp[]);
_Noreturn void _exit(int status);
int pause(void);
long syscall(long number, ...);
#endif
