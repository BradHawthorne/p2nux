# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""The shell apps on the host: each built with gcc against tinyio over the host's own system calls, then run on files
and pipes.

tinyio_sys.c is the board's system calls; here the shim below stands in for it with the host's read, write, open and
lseek, so what is tested is each app's logic (line counting, block boundaries, tail's ring, the digests, the exit
statuses), not the board's startup. The board's build is ../build.sh.
"""
import hashlib
from pathlib import Path
import subprocess
import tempfile
import unittest
import zlib

HERE = Path(__file__).resolve().parents[1]
SHIM = r'''
#include <fcntl.h>
#include <unistd.h>
#include "tinyio.h"
long p2_write(int fd, const void *buf, unsigned long n) { return write(fd, buf, n); }
long p2_read(int fd, void *buf, unsigned long n) { return read(fd, buf, n); }
#include <string.h>
long p2_open(const char *path, int flags) {         /* never the host's own init FIFO, whatever reads it, */
    /* nor the host's own uinput: the host's keyboards are none of the test's business either */
    return strcmp(path, "/dev/initctl") && strcmp(path, "/dev/uinput") ? open(path, flags) : -2;
}
long p2_close(int fd) { return close(fd); }
long p2_lseek(int fd, long offset, int whence) { off_t r = lseek(fd, offset, whence); return r < 0 ? -29 : (long)r; }
void p2_exit(int code) { _exit(code); }
long p2_sync(void) { return 0; }                    /* the host's disks are none of the test's business */
long p2_reboot(unsigned long magic, unsigned long magic2, unsigned long cmd, unsigned long arg) {
    (void)magic; (void)magic2; (void)cmd; (void)arg;
    return -1;                                      /* refused, as reboot(2) refuses a user: the host never reboots */
}
long p2_kill(long pid, int sig) { (void)pid; (void)sig; return -1; }   /* init is not the test's to signal */
long p2_ioctl(int fd, unsigned long req, void *arg) { (void)fd; (void)req; (void)arg; return -1; }
long p2_uname(struct p2_utsname *u) {
    static const char *const f[6] = { "Linux", "p2nux", "7.3.4", "#1 p2nux", "armv7ml", "(none)" };
    for (int i = 0; i < 6; ++i) {
        int k = 0;
        for (; f[i][k] && k < 64; ++k) u->field[i][k] = f[i][k];
        for (; k < 65; ++k) u->field[i][k] = 0;
    }
    return 0;
}
'''
APPS = ("head", "tail", "wc", "grep", "cksum", "sha256sum", "hexdump", "uname", "clear", "reboot", "typekeys")
RING = 16384        # tail.c's: a pipe keeps its last RING bytes


def last_lines(data, n):
    """POSIX tail -n: the last n lines, a final newline ending the last line."""
    if n == 0 or not data:
        return b""
    body = data[:-1] if data.endswith(b"\n") else data
    cut = len(body)
    for _ in range(n):
        cut = body.rfind(b"\n", 0, cut)
        if cut < 0:
            return data
    return data[cut + 1:]


def last_lines_of_pipe(data, n):
    """The same through tail's ring: lines that begin before the last RING bytes are gone, and then all RING bytes
    are printed."""
    out = last_lines(data, n)
    return data[-RING:] if len(out) > RING else out


def typed_forms(path, data):
    """(app, args, stdin, status, stdout) for a file at path holding data, five lines or more: POSIX's -n N and -nN,
    the obsolescent -N everyone types (head -3, tail -2), tail -n +N (from line N), and wc's -l, -w and -c (one count
    alone is printed bare, as wc does)."""
    p = str(path)
    rows = data.splitlines(True)
    lines, words = len(rows), len(data.split())
    return [
        ("head", ["-3", p], b"", 0, b"".join(rows[:3])),
        ("head", ["-1"], data, 0, rows[0]),
        ("head", ["-0", p], b"", 0, b""),
        ("head", ["-n3", p], b"", 0, b"".join(rows[:3])),
        ("head", ["-n", "2", p], b"", 0, b"".join(rows[:2])),
        ("head", ["-n", "x", p], b"", 2, b""),
        ("head", ["-3x", p], b"", 2, b""),
        ("tail", ["-2", p], b"", 0, b"".join(rows[-2:])),
        ("tail", ["-2"], data, 0, b"".join(rows[-2:])),
        ("tail", ["-n2", p], b"", 0, b"".join(rows[-2:])),
        ("tail", ["-n", "+2", p], b"", 0, b"".join(rows[1:])),
        ("tail", ["-n", "+4"], data, 0, b"".join(rows[3:])),
        ("tail", ["-n+1", p], b"", 0, data),
        ("tail", ["-n", "+0", p], b"", 0, data),
        ("tail", ["-n", "+%d" % (lines + 5), p], b"", 0, b""),
        ("tail", ["-n", "+", p], b"", 2, b""),
        ("tail", ["-2x", p], b"", 2, b""),
        ("wc", ["-l", p], b"", 0, b"%d %s\n" % (lines, p.encode())),
        ("wc", ["-l"], data, 0, b"%d\n" % lines),
        ("wc", ["-w"], data, 0, b"%d\n" % words),
        ("wc", ["-c"], data, 0, b"%d\n" % len(data)),
        ("wc", ["-lc"], data, 0, b"%7d %7d\n" % (lines, len(data))),
        ("wc", ["-c", "-l", p], b"", 0, b"%7d %7d %s\n" % (lines, len(data), p.encode())),
        ("wc", ["-lwc"], data, 0, b"%7d %7d %7d\n" % (lines, words, len(data))),
        ("wc", ["-x"], data, 2, b""),
        ("wc", ["-"], data, 2, b""),
    ]


class ShellApps(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        d = Path(cls.tmp.name)
        (d / "shim.c").write_text(SHIM)
        cls.bin = {}
        for app in APPS:
            out = d / app
            subprocess.run(["gcc", "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-D_DEFAULT_SOURCE", "-I", str(HERE), str(HERE / f"{app}.c"), str(HERE / "tinyio.c"),
                            str(d / "shim.c"), "-o", str(out)], check=True)
            cls.bin[app] = str(out)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_app(self, app, args, stdin=None):
        return subprocess.run([self.bin[app], *args], input=stdin, capture_output=True, timeout=20)

    def test_tail_file_and_pipe_match_posix(self):
        lines = b"".join(b"%d\n" % i for i in range(1, 2001))
        long_lines = b"".join(b"%04d" % i + b"x" * (300 + i % 700) + b"\n" for i in range(60))
        inputs = [b"", b"a", b"a\n", b"a\nb", b"a\nb\n", b"\n\n\n", lines, lines[:-1], long_lines,
                  b"x" * 1500, b"x" * 511 + b"\n" + b"y" * 512 + b"\n"]
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "in"
            for data in inputs:
                path.write_bytes(data)
                for n in (0, 1, 2, 3, 10, 100, 5000):
                    with self.subTest(size=len(data), n=n, via="file"):
                        r = self.run_app("tail", ["-n", str(n), str(path)])
                        self.assertEqual((r.returncode, r.stdout), (0, last_lines(data, n)))
                    with self.subTest(size=len(data), n=n, via="pipe"):
                        r = self.run_app("tail", ["-n", str(n)], stdin=data)
                        self.assertEqual((r.returncode, r.stdout), (0, last_lines_of_pipe(data, n)))
            path.write_bytes(lines)
            self.assertEqual(self.run_app("tail", [str(path)]).stdout, last_lines(lines, 10))   # ten by default
            self.assertEqual(self.run_app("tail", ["-n", "3", "-"], stdin=lines).stdout, last_lines(lines, 3))

    def test_tail_pipe_keeps_its_last_16_kib(self):
        big = b"".join(b"%06d\n" % i for i in range(5000))             # 35 KB through a pipe
        self.assertEqual(self.run_app("tail", ["-n", "4"], stdin=big).stdout, last_lines(big, 4))
        self.assertEqual(self.run_app("tail", ["-n", "100000"], stdin=big).stdout, big[-RING:])

    def test_tail_usage_and_errors(self):
        for args in (["-n"], ["-n", "x"], ["-q"], ["a", "b"]):
            with self.subTest(args=args):
                r = self.run_app("tail", args, stdin=b"")
                self.assertEqual(r.returncode, 2)
                self.assertIn(b"usage: tail", r.stderr)
        self.assertEqual(self.run_app("tail", ["/no/such/file"]).returncode, 1)

    def test_the_forms_people_type(self):
        data = b"".join(b"line %d of the file\n" % i for i in range(1, 8))
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "f"
            path.write_bytes(data)
            for app, args, stdin, status, out in typed_forms(path, data):
                with self.subTest(app=app, args=args[:2]):
                    r = self.run_app(app, args, stdin=stdin)
                    self.assertEqual((r.returncode, r.stdout), (status, out))
                    if status == 2:
                        self.assertIn(b"usage: " + app.encode(), r.stderr)

    def test_grep_flags_and_statuses(self):
        text = b"alpha\nBeta\ngamma alpha\ndelta\n"
        with tempfile.TemporaryDirectory() as d:
            a, b = Path(d) / "a", Path(d) / "b"
            a.write_bytes(text)
            b.write_bytes(b"no match here\n")
            cases = [
                (["alpha", str(a)], 0, b"alpha\ngamma alpha\n"),
                (["-n", "alpha", str(a)], 0, b"1:alpha\n3:gamma alpha\n"),
                (["-c", "a", str(a)], 0, b"4\n"),
                (["-v", "alpha", str(a)], 0, b"Beta\ndelta\n"),
                (["-i", "beta", str(a)], 0, b"Beta\n"),
                (["-l", "alpha", str(a), str(b)], 0, str(a).encode() + b"\n"),
                (["-c", "alpha", str(a), str(b)], 0, str(a).encode() + b":2\n" + str(b).encode() + b":0\n"),
                (["zeta", str(a)], 1, b""),
            ]
            for args, status, out in cases:
                with self.subTest(args=args[:-1]):
                    r = self.run_app("grep", args)
                    self.assertEqual((r.returncode, r.stdout), (status, out))
            r = self.run_app("grep", ["alpha"], stdin=text)
            self.assertEqual((r.returncode, r.stdout), (0, b"alpha\ngamma alpha\n"))
            self.assertEqual(self.run_app("grep", ["alpha", str(Path(d) / "missing")]).returncode, 2)
            long_line = b"x" * 5000 + b"needle" + b"y" * 100 + b"\n"
            self.assertEqual(self.run_app("grep", ["-c", "needle"], stdin=long_line).stdout, b"1\n")

    def test_the_digests_are_the_standard_ones(self):
        """sha256sum is FIPS 180-4's SHA-256 (hashlib's), cksum the IEEE CRC32 (zlib's), at every padding
        boundary of a 64-byte block and across reads"""
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "f"
            for n in (0, 1, 55, 56, 63, 64, 65, 119, 120, 255, 256, 257, 100000):
                data = bytes((i * 7 + n) & 255 for i in range(n))
                path.write_bytes(data)
                with self.subTest(bytes=n):
                    r = self.run_app("sha256sum", [str(path)])
                    self.assertEqual((r.returncode, r.stdout),
                                     (0, f"{hashlib.sha256(data).hexdigest()}  {path}\n".encode()))
                    r = self.run_app("sha256sum", [], stdin=data)
                    self.assertEqual(r.stdout, f"{hashlib.sha256(data).hexdigest()}  -\n".encode())
                    r = self.run_app("cksum", [str(path)])
                    self.assertEqual((r.returncode, r.stdout), (0, f"{zlib.crc32(data):08x} {n} {path}\n".encode()))
            self.assertEqual(self.run_app("sha256sum", [str(Path(d) / "missing")]).returncode, 1)

    def test_hexdump_is_canonical(self):
        """hexdump -C's lines as util-linux prints them: the offset, sixteen bytes in hex in two groups of eight, the
        printable ones between bars; it ends without util-linux's final line of the length alone"""
        def canonical(data):
            out = b""
            for at in range(0, len(data), 16):
                row = data[at:at + 16]
                cells = [f"{c:02x} " for c in row] + ["   "] * (16 - len(row))
                text = "".join(chr(c) if 32 <= c < 127 else "." for c in row)
                out += f"{at:08x}  {''.join(cells[:8])} {''.join(cells[8:])} |{text}|\n".encode()
            return out
        for data in (b"", b"AB", bytes(range(20)), bytes(range(256)), b"x" * 32):
            with self.subTest(bytes=len(data)):
                r = self.run_app("hexdump", [], stdin=data)
                self.assertEqual((r.returncode, r.stdout), (0, canonical(data)))

    def test_typekeys_checks_its_text_first(self):
        """typekeys: usage with no text (1); a character no US key types refuses the whole text before any key
        (1); with no /dev/uinput, as on the host here and on a production board, status 2 and says so"""
        r = self.run_app("typekeys", [])
        self.assertEqual(r.returncode, 1)
        self.assertIn(b"usage", r.stderr)
        r = self.run_app("typekeys", ["ok", "caf\xc3\xa9"])
        self.assertEqual((r.returncode, r.stderr), (1, b"typekeys: no key types character 0xc3\n"))
        r = self.run_app("typekeys", ["echo hello > /tmp/screen\\n"])
        self.assertEqual(r.returncode, 2)
        self.assertIn(b"no virtual keyboards", r.stderr)

    def test_uname_clear_and_reboot(self):
        self.assertEqual(self.run_app("uname", []).stdout, b"Linux\n")
        self.assertEqual(self.run_app("uname", ["-a"]).stdout, b"Linux p2nux 7.3.4 #1 p2nux armv7ml\n")
        self.assertEqual(self.run_app("uname", ["-mr"]).stdout, b"7.3.4 armv7ml\n")
        self.assertEqual(self.run_app("uname", ["-x"]).returncode, 2)
        self.assertEqual(self.run_app("clear", []).stdout, b"\033[2J\033[H")
        # the shim has no /dev/initctl and refuses the signal: the request is refused, not hung on
        r = self.run_app("reboot", [])
        self.assertEqual((r.returncode, r.stderr), (1, b"reboot: not permitted\n"))
        self.assertEqual(self.run_app("reboot", ["now"]).returncode, 2)


if __name__ == "__main__":
    unittest.main()
