# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""The startup's relocation (../fixup.h) on the host, under ASan and UBSan: a loadmap of two segments that moved
apart, a fixup list over a buffer standing in for memory, and each rule of the contract its comment gives."""
import importlib.util
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(HERE.parents[1] / "tools"))
from bench import paths  # noqa: E402

spec = importlib.util.spec_from_file_location("fdpic_check", HERE / "check.py")
check = importlib.util.module_from_spec(spec)
spec.loader.exec_module(check)
cross = paths.cross_prefix
HARNESS = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
static uint32_t mem[0x100];                         /* the process: text at 0x100, data at 0x300 */
static uint32_t *check(uint32_t a) {
    if (a < 0x100 || a + 4 > sizeof(mem) || a % 4) { printf("bad word %#x\n", a); exit(3); }
    return &mem[a / 4];
}
#define P2_WORD(a) (*check(a))
#include "fixup.h"
static union { struct p2_loadmap m; unsigned char b[sizeof(struct p2_loadmap) + 2 * sizeof(struct p2_loadseg)]; } u;
static uint32_t get(uint32_t a) { return P2_WORD(a); }
static void put(uint32_t a, uint32_t v) { P2_WORD(a) = v; }
int main(void) {
    /* linked: text 0x10000-0x10100, data 0x11000-0x11040; loaded at 0x100 and 0x300 */
    u.m.version = 0; u.m.nsegs = 2;
    u.m.segs[0] = (struct p2_loadseg){ 0x100, 0x10000, 0x100 };
    u.m.segs[1] = (struct p2_loadseg){ 0x300, 0x11000, 0x40 };
    printf("reloc %#x %#x %#x %#x %#x %#x\n", p2_reloc(&u.m, 0x10000), p2_reloc(&u.m, 0x100ff),
           p2_reloc(&u.m, 0x11010), p2_reloc(&u.m, 0x11040), p2_reloc(&u.m, 0), p2_reloc(&u.m, 0x20000));
    put(0x300, 0x10020);        /* a pointer into text */
    put(0x304, 0x11008);        /* into data */
    put(0x308, 0x11040);        /* one past data's end */
    put(0x30c, 0);              /* an unused weak function's null */
    put(0x310, 0x10044);        /* named by an entry of 0xffffffff only: stays */
    uint32_t list[] = { 0x11000, 0x11004, 0x11008, 0x1100c, P2_FIXUP_NONE, 0x11020 };
    uint32_t got = p2_fixup(&u.m, list, list + 6);
    printf("got %#x words %#x %#x %#x %#x %#x\n", got, get(0x300), get(0x304), get(0x308), get(0x30c), get(0x310));
    printf("empty %#x\n", p2_fixup(&u.m, list, list));
    uint32_t only[] = { 0x11020 };
    printf("only %#x\n", p2_fixup(&u.m, only, only + 1));
    return 0;
}
'''


class Fixup(unittest.TestCase):
    def test_contract(self):
        with tempfile.TemporaryDirectory() as d:
            src, exe = Path(d) / "h.c", Path(d) / "h"
            src.write_text(HARNESS)
            subprocess.run(["gcc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover=all", "-I", str(HERE), str(src), "-o", str(exe)], check=True)
            out = subprocess.run([str(exe)], capture_output=True, text=True, check=True).stdout.splitlines()
        # each segment by its own delta, one past an end kept in its segment, foreign values unchanged
        self.assertEqual(out[0], "reloc 0x100 0x1ff 0x310 0x340 0 0x20000")
        # the GOT is the list's last entry; 0xffffffff names nothing; a null stays null
        self.assertEqual(out[1], "got 0x320 words 0x120 0x308 0x340 0 0x10044")
        self.assertEqual(out[2], "empty 0")
        self.assertEqual(out[3], "only 0x320")


if __name__ == "__main__":
    unittest.main()


STARTUP = HERE.parent / "shell-apps"


@unittest.skipUnless(shutil.which(cross() + "gcc"), "no FDPIC cross compiler")
class Built(unittest.TestCase):
    """The probe and an app built as shell-apps/build.sh builds them: the probe keeps its pointers as fixups, every
    one in writable data, and neither links an object of the C library."""

    def link(self, d, name, source):
        out, mapfile = Path(d) / name, Path(d) / (name + ".map")
        objs = []
        for src in (HERE / "start.S", HERE / "start.c", STARTUP / "tinyio.c", STARTUP / "tinyio_sys.c", source):
            obj = Path(d) / (src.stem + src.suffix.replace(".", "_") + ".o")
            subprocess.run(["sh", "-ec", f"cross={cross()}; . {HERE / 'flags.sh'}; "
                            f'"${{cross}}gcc" $fdpic_cflags -ffreestanding -fno-builtin -c {src} -o {obj}'], check=True)
            objs.append(str(obj))
        subprocess.run(["sh", "-ec", f"cross={cross()}; . {HERE / 'flags.sh'}; "
                        f'"${{cross}}gcc" $fdpic_cflags $fdpic_ldflags -Wl,-z,stack-size=4096 -nostdlib '
                        f'-Wl,-Map={mapfile} {" ".join(objs)} -lgcc -o {out}; "${{cross}}strip" $fdpic_strip {out}'],
                       check=True)
        return out.read_bytes(), mapfile.read_text()

    def test_probe_and_app(self):
        with tempfile.TemporaryDirectory() as d:
            probe, probe_map = self.link(d, "fixprobe", HERE / "tests" / "fixprobe.c")
            head, head_map = self.link(d, "head", STARTUP / "head.c")
        details = check.elf_details(probe, 4096)
        self.assertEqual(details["writable_static_fixups"], 13)     # 3 words, 2 ops, 3 where, greeting, 4 GOT words
        self.assertEqual(check.elf_details(head, 4096)["static_fixup_count"], 0)
        for text in (probe_map, head_map):
            self.assertNotIn("libc.a", text)
            self.assertNotIn("crt1.o", text)
