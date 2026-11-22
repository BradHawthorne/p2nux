#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""The board's libc (userspace/libc), on the host and against the kernel's own definitions.

Strings: the libc's string, number and environment functions built for the host, every name prefixed (rename.h),
and run beside glibc's on the same cases (driver.c); the account-line parser (ent.h) with them.

Layout: each structure the kernel fills or reads as the libc passes it through, and the constants the libc defines
itself, compiled twice with the cross compiler: once on the libc's headers, once on Linux's UAPI headers alone, and
the two compared. Where the kernel's definition is not in UAPI, the value pinned here is the kernel source's, named
beside it. Skipped without the cross toolchain.

Linked: init, built by userspace/fruitjam/build.sh, links nothing of the toolchain's C library.
"""
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
LIBC = HERE.parent
USERSPACE = LIBC.parent
BUILD = Path(os.environ.get("P2NUX_BUILD", Path.home() / "p2linux-build"))
CROSS = os.environ.get("CROSS_COMPILE", str(BUILD / "toolchain/bin/arm-uclinuxfdpiceabi-"))
HAVE_CROSS = shutil.which(CROSS + "gcc") is not None


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, errors="replace", **kw)
    if r.returncode:
        raise AssertionError(f"{' '.join(map(str, cmd))}\n{r.stdout}{r.stderr}")
    return r.stdout


def uapi_dir(tmp, include):
    """linux/, asm/ and asm-generic/ alone, as links: a C library's headers beside them are not seen."""
    d = Path(tmp) / "uapi"
    d.mkdir()
    for name, src in include.items():
        os.symlink(src, d / name)
    return d


class Strings(unittest.TestCase):
    def test_against_glibc(self):
        with tempfile.TemporaryDirectory() as tmp:
            multiarch = run(["gcc", "-print-multiarch"]).strip()
            uapi = uapi_dir(tmp, {"linux": "/usr/include/linux", "asm-generic": "/usr/include/asm-generic",
                                  "asm": f"/usr/include/{multiarch}/asm"})
            gcc_inc = run(["gcc", "-print-file-name=include"]).strip()
            objs = []
            for name in ("string", "stdlib"):
                obj = Path(tmp) / f"{name}.o"
                run(["gcc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-ffreestanding",
                     "-fno-tree-loop-distribute-patterns", "-nostdinc", "-isystem", LIBC / "include", "-isystem", uapi,
                     "-isystem", gcc_inc, "-include", HERE / "rename.h", "-c", LIBC / f"{name}.c", "-o", obj])
                objs.append(obj)
            exe = Path(tmp) / "driver"
            run(["gcc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-fno-builtin", HERE / "driver.c", *objs,
                 "-o", exe])
            out = run([exe])
            self.assertEqual(out, "driver: ok\n")


# (what, the libc's expression, the kernel's: a UAPI expression, or an int pinned from the kernel source named)
LAYOUT = [
    ("sizeof stat", "sizeof(struct stat)", "sizeof(struct stat64)"),
    *[(f"stat.{f}", f"offsetof(struct stat, {f})", f"offsetof(struct stat64, {f})") for f in (
        "st_dev", "__st_ino", "st_mode", "st_nlink", "st_uid", "st_gid", "st_rdev", "st_size", "st_blksize",
        "st_blocks", "st_atime", "st_mtime", "st_ctime", "st_ino")],
    ("sizeof statfs", "sizeof(struct statfs)", "sizeof(struct statfs64)"),
    *[(f"statfs.{f}", f"offsetof(struct statfs, {f})", f"offsetof(struct statfs64, {f})") for f in (
        "f_type", "f_bsize", "f_blocks", "f_bfree", "f_bavail", "f_files", "f_ffree", "f_fsid", "f_namelen",
        "f_frsize", "f_flags")],
    ("sizeof utsname", "sizeof(struct utsname)", "sizeof(struct new_utsname)"),
    *[(f"utsname.{f}", f"offsetof(struct utsname, {f})", f"offsetof(struct new_utsname, {f})") for f in (
        "nodename", "release", "version", "machine", "domainname")],
    ("sizeof timespec", "sizeof(struct timespec)", "sizeof(struct __kernel_timespec)"),
    ("timespec.tv_nsec", "offsetof(struct timespec, tv_nsec)", "offsetof(struct __kernel_timespec, tv_nsec)"),
    # include/linux/signal_types.h's struct sigaction, rt_sigaction's (handler, flags, restorer, a 64-bit mask)
    ("sizeof sigaction", "sizeof(struct sigaction)", 20),
    ("sigaction.sa_flags", "offsetof(struct sigaction, sa_flags)", 4),
    ("sigaction.sa_mask", "offsetof(struct sigaction, sa_mask)", 12),
    ("sizeof sigset_t", "sizeof(sigset_t)", 8),
    # include/linux/dirent.h's struct linux_dirent64, which getdents64 writes
    ("dirent.d_off", "offsetof(struct dirent, d_off)", 8),
    ("dirent.d_reclen", "offsetof(struct dirent, d_reclen)", 16),
    ("dirent.d_type", "offsetof(struct dirent, d_type)", 18),
    ("dirent.d_name", "offsetof(struct dirent, d_name)", 19),
    # include/uapi/linux/if.h's struct ifreq: the name, then a 16-byte union (its header needs a C library's socket.h)
    ("sizeof ifreq", "sizeof(struct ifreq)", 32),
    ("ifreq.ifr_flags", "offsetof(struct ifreq, ifr_flags)", 16),
    *[(n, n, n) for n in (
        "SIGHUP", "SIGINT", "SIGQUIT", "SIGILL", "SIGTRAP", "SIGABRT", "SIGBUS", "SIGFPE", "SIGKILL", "SIGUSR1",
        "SIGSEGV", "SIGUSR2", "SIGPIPE", "SIGALRM", "SIGTERM", "SIGSTKFLT", "SIGCHLD", "SIGCONT", "SIGSTOP",
        "SIGTSTP", "SIGTTIN", "SIGTTOU", "SIGURG", "SIGXCPU", "SIGXFSZ", "SIGVTALRM", "SIGPROF", "SIGWINCH",
        "SIGIO", "SIGPWR", "SIGSYS", "SA_NOCLDSTOP", "SA_NOCLDWAIT", "SA_SIGINFO", "SA_ONSTACK", "SA_RESTART",
        "SA_NODEFER", "SA_RESETHAND", "SIG_BLOCK", "SIG_UNBLOCK", "SIG_SETMASK",
        "S_IFMT", "S_IFSOCK", "S_IFLNK", "S_IFREG", "S_IFBLK", "S_IFDIR", "S_IFCHR", "S_IFIFO", "S_ISUID", "S_ISGID",
        "S_ISVTX", "S_IRWXU", "S_IRWXG", "S_IRWXO", "WNOHANG", "WUNTRACED", "WCONTINUED", "CLOCK_REALTIME",
        "CLOCK_MONOTONIC", "TIMER_ABSTIME")],
    # include/linux/stat.h, the kernel's own
    ("UTIME_NOW", "UTIME_NOW", (1 << 30) - 1),
    ("UTIME_OMIT", "UTIME_OMIT", (1 << 30) - 2),
    # include/uapi/linux/if.h (not included: see ifreq above)
    ("IFNAMSIZ", "IFNAMSIZ", 16),
    ("O_ASYNC", "O_ASYNC", "FASYNC"),
]
OURS_INCLUDES = ("stddef.h", "signal.h", "sys/stat.h", "sys/statfs.h", "sys/utsname.h", "time.h", "dirent.h",
                 "net/if.h", "sys/wait.h", "fcntl.h")
UAPI_INCLUDES = ("stddef.h", "asm/stat.h", "asm/statfs.h", "linux/utsname.h", "linux/time_types.h", "asm/signal.h",
                 "linux/stat.h", "linux/wait.h", "linux/time.h", "linux/fcntl.h")


@unittest.skipUnless(HAVE_CROSS, "no cross toolchain")
class Layout(unittest.TestCase):
    def values(self, tmp, name, includes, exprs, flags):
        src = Path(tmp) / f"{name}.c"
        src.write_text("".join(f"#include <{h}>\n" for h in includes) +
                       "const unsigned long long v[] = {\n" + "".join(f"    (unsigned long long)({e}),\n" for e in exprs)
                       + "};\n")
        obj, raw = Path(tmp) / f"{name}.o", Path(tmp) / f"{name}.bin"
        run([CROSS + "gcc", "-std=c11", "-Wall", "-Werror", "-mcpu=cortex-m33", "-mthumb", "-c", src, "-o", obj, *flags])
        run([CROSS + "objcopy", "-O", "binary", "-j", ".rodata", obj, raw])
        data = raw.read_bytes()
        return [int.from_bytes(data[i:i + 8], "little") for i in range(0, len(data), 8)]

    def test_against_uapi(self):
        gcc_inc = run([CROSS + "gcc", "-print-file-name=include"]).strip()
        target = Path(run([CROSS + "gcc", "-print-libgcc-file-name"]).strip()).parent / "../../../../arm-uclinuxfdpiceabi/include"
        with tempfile.TemporaryDirectory() as tmp:
            uapi = uapi_dir(tmp, {n: target.resolve() / n for n in ("linux", "asm", "asm-generic")})
            base = ["-nostdinc", "-isystem", uapi, "-isystem", gcc_inc]
            ours = self.values(tmp, "ours", OURS_INCLUDES, [o for _, o, _ in LAYOUT],
                               ["-nostdinc", "-isystem", LIBC / "include", *base[1:]])
            kernel_exprs = [str(k) if isinstance(k, int) else k for _, _, k in LAYOUT]
            theirs = self.values(tmp, "uapi", UAPI_INCLUDES, kernel_exprs, base)
        self.assertEqual(len(ours), len(LAYOUT))
        for (what, _, _), a, b in zip(LAYOUT, ours, theirs):
            with self.subTest(what=what):
                self.assertEqual(a, b)


@unittest.skipUnless(HAVE_CROSS, "no cross toolchain")
class Linked(unittest.TestCase):
    def test_init_links_no_other_libc(self):
        with tempfile.TemporaryDirectory() as tmp:
            env = dict(os.environ, OUT=tmp, CROSS_COMPILE=CROSS)
            run(["sh", USERSPACE / "fruitjam/build.sh"], env=env)
            inputs = set()
            for line in (Path(tmp) / "init.map").read_text().splitlines():
                for word in line.split():
                    if word.endswith((".a", ".o")) or ".a(" in word:
                        inputs.add(word)
            toolchain = {w for w in inputs if str(BUILD / "toolchain") in w or "/toolchain/" in w}
            self.assertTrue(toolchain, "no toolchain input at all: the map was not read")
            self.assertEqual({w for w in toolchain if "libgcc.a" not in w}, set())


if __name__ == "__main__":
    unittest.main()
