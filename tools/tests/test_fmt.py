# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""boot/stub/fmt.c against the host C library's snprintf, the reference: the same text and the same return for every
format the stub's log lines use and their edges (zero, the extremes, widths narrower and wider than the value, the
- and 0 flags), and the same truncation at every buffer size. Then every format string in boot/stub's sources is
checked to use only the conversions fmt.c has."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

STUB = Path(__file__).resolve().parents[2] / "boot/stub"

CASES = r"""
	CASE("plain text, no conversion");
	CASE("%d|%d|%d|%d|%d", 0, 1, -1, INT_MAX, INT_MIN);
	CASE("%u|%u|%u", 0u, 1u, UINT_MAX);
	CASE("%x|%x|%x", 0u, 0xdeadbeefu, UINT_MAX);
	CASE("%08x|%02x|%02x|%8x|%-8x|", 0x1fu, 0x5u, 0x1abu, 0xabcu, 0xabcu);
	CASE("%lu|%lu|%ld|%ld|%ld", 0ul, ULONG_MAX, -5l, LONG_MAX, LONG_MIN);
	CASE("%08lx|%04lx|%lx|%016lx", 0x1234ul, 0xabcul, ULONG_MAX, 0x1ul);
	CASE("%5d|%-5d|%05d|%-05d|%5d|%05d|", 42, 42, -42, -42, -12345678, 7);
	CASE("%1d|%2d|%3d|%10u|%010u|", 12345, -1, -1, 4000000000u, 4000000000u);
	CASE("%s|%10s|%-10s|%s|%3s|", "abc", "abc", "abc", "", "abcdef");
	CASE("%c|%3c|%-3c|", 'x', 'y', 'z');
	CASE("%%|100%%|%d%%", 50);
	CASE("psram=ok bytes=%u\r\n", 8388608u);
	CASE("clocks=FAIL want_sys=%lu want_usb=%lu; kernel handoff blocked\r\n", 324000000ul, 48000000ul);
	CASE("pc=%08lx lr=%08lx xpsr=%08lx cfsr=%08lx %02x %04lx", 0x10001234ul, 0xfffffff9ul, 0x61000000ul, 0x400ul,
	     0x3u, 0x2eul);
"""

HARNESS = r"""
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include "fmt.h"

static int bad;

#define CASE(...) do {								\
	char a[160], b[160];							\
	int ra = fmt(a, sizeof(a), __VA_ARGS__);				\
	int rb = snprintf(b, sizeof(b), __VA_ARGS__);				\
	if (ra != rb || strcmp(a, b)) {						\
		printf("BAD line %d: ours %d [%s], snprintf %d [%s]\n", __LINE__, ra, a, rb, b); \
		bad++;								\
	} else									\
		printf("ok\n");							\
} while (0)

int main(void)
{
@CASES@
	/* truncation: every buffer size from 0 to past the whole, with a sentinel past what each may write */
	for (size_t size = 0; size < 24; size++) {
		char a[32], b[32];

		memset(a, '#', sizeof(a));
		memset(b, '#', sizeof(b));
		int ra = fmt(a, size, "%5d|%s|%04x", -42, "abc", 0xbeu);
		int rb = snprintf(b, size, "%5d|%s|%04x", -42, "abc", 0xbeu);

		if (ra != rb || memcmp(a, b, sizeof(a))) {
			printf("BAD truncation at size %zu\n", size);
			bad++;
		} else
			printf("ok\n");
	}
	/* ours alone: a conversion fmt.c does not have is copied out as written */
	char c[32];
	int rc = fmt(c, sizeof(c), "a%qb%5.2fc");

	printf("%s %d %s\n", strcmp(c, "a%qb%5.2fc") ? "BAD" : "ok", rc, c);
	return bad != 0;
}
"""


def run():
    cc = shutil.which("cc") or shutil.which("gcc")
    if cc is None:
        raise unittest.SkipTest("no host C compiler")
    with tempfile.TemporaryDirectory() as d:
        src, exe = Path(d) / "h.c", Path(d) / "h"
        src.write_text(HARNESS.replace("@CASES@", CASES))
        subprocess.run([cc, "-std=c99", "-Wall", "-Wextra", "-Werror", "-Wno-format", "-fsanitize=undefined,address",
                        "-fno-sanitize-recover", "-I", str(STUB), str(STUB / "fmt.c"), str(src), "-o", str(exe)],
                       check=True)
        return subprocess.run([str(exe)], capture_output=True, text=True)


# What fmt.c parses: flags, a width, l, and one of its conversions
OURS = re.compile(r"%[-0]*[0-9]*l?[ducxs%]")
ANY = re.compile(r"%[-+ #0]*[0-9*]*(?:\.[0-9*]+)?(?:hh|h|ll|l|j|z|t|L)?[a-zA-Z%]")
STRING = re.compile(r'"((?:[^"\\\n]|\\.)*)"')


class Formatter(unittest.TestCase):
    def test_the_same_as_snprintf(self):
        r = run()
        lines = r.stdout.splitlines()
        self.assertEqual([line for line in lines if not line.startswith("ok")], [], r.stdout + r.stderr)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(len(lines), CASES.count("CASE(") + 24 + 1)

    def test_the_stub_uses_only_these_conversions(self):
        found = []
        for path in sorted(STUB.glob("*.[ch]")):
            for lit in STRING.findall(path.read_text()):
                for conv in ANY.findall(lit):
                    if not OURS.fullmatch(conv):
                        found.append(f"{path.name}: {conv} in \"{lit}\"")
        self.assertEqual(found, [])


if __name__ == "__main__":
    unittest.main()
