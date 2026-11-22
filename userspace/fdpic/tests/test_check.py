# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""The FDPIC recipe and its gate, on programs the cross toolchain builds here.

A program built by the recipe (flags.sh, the board's startup start.S and start.c, and its libc, ../libc) passes
check.py; the same program linked with GCC's default startup files and the toolchain's own C library is refused,
since crtbeginT.o's registration puts fixups in the read-only text. A model of two no-MMU execs sharing that text
(Exec below, relocating as fixup.h does) shows why: the recipe's program keeps every read-only byte across 21 execs,
and the default one has its shared text rewritten by its first exec, which the second then reads as pointers that
are no longer the file's. The gate also refuses a program whose writable segment is marked read-only, and a stack
other than the one asked for.
"""
import importlib.util
from pathlib import Path
import shutil
import struct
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

PROGRAM = r'''
#include <string.h>
#include <unistd.h>
static const char *const names[] = {"one\n", "two\n", "three\n"};
int main(int argc, char **argv) { (void)argv; const char *s = names[argc % 3]; return write(1, s, strlen(s)) < 0; }
'''


cross = paths.cross_prefix


def build(d, recipe=True, stack=4096):
    """the program, built and stripped as the board's are (or with GCC's own startup files and the toolchain's C
    library): its bytes"""
    src, out = Path(d) / "p.c", Path(d) / ("recipe" if recipe else "default")
    src.write_text(PROGRAM)
    lines = [f"cross={cross()}", f". {HERE / 'flags.sh'}"]
    if recipe:
        lines += [f"libc_dir={HERE.parent / 'libc'} libc_out={d}/libc",
                  'OUT="$libc_out" sh "$libc_dir/build.sh"', '. "$libc_dir/flags.sh"',
                  f'"${{cross}}gcc" $fdpic_cflags -c {HERE / "start.S"} -o {d}/start.o',
                  f'"${{cross}}gcc" $fdpic_cflags -c {HERE / "start.c"} -o {d}/start_c.o',
                  f'"${{cross}}gcc" $fdpic_cflags $libc_cflags $fdpic_ldflags -Wl,-z,stack-size={stack} -nostdlib '
                  f'{d}/start.o {d}/start_c.o {src} "$libc_a" -lgcc -o {out}']
    else:
        lines.append(f'"${{cross}}gcc" $fdpic_cflags $fdpic_ldflags -Wl,-z,stack-size={stack} {src} -o {out}')
    lines.append(f'"${{cross}}strip" $fdpic_strip {out}')
    subprocess.run(["sh", "-ec", "\n".join(lines)], check=True)
    return out.read_bytes()


class Exec:
    """A program's load segments placed as a no-MMU kernel places them, and relocated as fixup.h relocates: each
    .rofixup target holds a pointer into the file's segments, rewritten to the same place in the process's copy (one
    past a segment's end is that segment's; an address in none of them is left as it is). A read-only segment is
    placed once and shared: a later exec gets the first exec's bytes, as binfmt_elf_fdpic and nommu.c give it."""

    def __init__(self, data):
        self.data = data
        fields = struct.unpack_from("<HHIIIIIHHHHHH", data, 16)
        self.loads = [p for i in range(fields[9])
                      if (p := struct.unpack_from("<8I", data, fields[4] + i * fields[8]))[0] == 1]
        named = check.sections(data, fields[5], fields[10], fields[11], fields[12])
        _, _, offset, size = named[".rofixup"]
        self.targets = [t for t in struct.unpack_from(f"<{size // 4}I", data, offset)[:-1] if t != 0xFFFFFFFF]

    def mapping(self, shared=None, generation=0):
        out = []
        for i, p in enumerate(self.loads):
            if shared is not None and not p[6] & check.PF_W:
                out.append(shared[i])                           # the read-only segment the first exec placed
            else:
                content = bytearray(self.data[p[1]:p[1] + p[4]]) + bytes(p[5] - p[4])
                out.append((0x11010000 + i * 0x20000 + generation * 0x10000, content))
        return out

    def locate(self, pointer):
        for i, p in enumerate(self.loads):
            if 0 <= pointer - p[2] < p[5]:
                return i, pointer - p[2]
        for i, p in enumerate(self.loads):
            if pointer - p[2] == p[5]:
                return i, p[5]
        return None

    def relocate(self, mapping):
        """the exec's fixups applied; how many pointers that were nonzero in the file became invalid"""
        invalid = 0
        for target in self.targets:
            i, at = self.locate(target)
            content = mapping[i][1]
            pointed = self.locate(struct.unpack_from("<I", content, at)[0])
            # a null (an unused weak function's slot) is in no segment and stays null: only a pointer nonzero in the
            # file counts, one that the first exec turned into its own process's address
            if pointed is None:
                if struct.unpack_from("<I", self.data, self.loads[i][1] + at)[0]:
                    invalid += 1
                continue
            struct.pack_into("<I", content, at, mapping[pointed[0]][0] + pointed[1])
        return invalid

    def shared_bytes_changed(self, mapping):
        return sum(sum(a != b for a, b in zip(self.data[p[1]:p[1] + p[4]], mapping[i][1]))
                   for i, p in enumerate(self.loads) if not p[6] & check.PF_W)


@unittest.skipUnless(shutil.which(cross() + "gcc"), f"needs the cross toolchain ({cross()}gcc)")
class Recipe(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.recipe = build(cls.tmp.name)
        cls.default = build(cls.tmp.name, recipe=False)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def test_the_recipe_passes(self):
        report = check.elf_details(self.recipe, 4096)
        self.assertEqual(report["requested_stack_bytes"], 4096)
        self.assertGreater(report["writable_static_fixups"], 0)
        self.assertEqual(report["writable_static_fixups"], report["static_fixup_count"])

    def test_the_default_startup_is_refused(self):
        with self.assertRaisesRegex(ValueError, "modifies a shared read-only load segment"):
            check.elf_details(self.default, 4096)

    def test_shared_text_survives_every_exec(self):
        elf = Exec(self.recipe)
        first = elf.mapping()
        self.assertEqual(elf.relocate(first), 0)
        self.assertEqual(elf.shared_bytes_changed(first), 0)
        for generation in range(1, 21):
            self.assertEqual(elf.relocate(elf.mapping(first, generation)), 0)
        self.assertEqual(elf.shared_bytes_changed(first), 0)

    def test_the_default_startup_corrupts_the_second_exec(self):
        """the negative control: the model reproduces the defect the gate refuses"""
        elf = Exec(self.default)
        first = elf.mapping()
        self.assertEqual(elf.relocate(first), 0)
        self.assertGreater(elf.shared_bytes_changed(first), 0)
        self.assertGreater(elf.relocate(elf.mapping(first, 1)), 0)

    def test_a_damaged_segment_and_a_wrong_stack_are_refused(self):
        damaged = bytearray(self.recipe)
        fields = struct.unpack_from("<HHIIIIIHHHHHH", damaged, 16)
        for i in range(fields[9]):
            at = fields[4] + i * fields[8]
            p = struct.unpack_from("<8I", damaged, at)
            if p[0] == 1 and p[6] & check.PF_W:
                struct.pack_into("<I", damaged, at + 24, p[6] & ~check.PF_W)
        with self.assertRaisesRegex(ValueError, "shared read-only"):
            check.elf_details(bytes(damaged), 4096)
        with self.assertRaisesRegex(ValueError, "8192-byte GNU_STACK"):
            check.elf_details(self.recipe, 8192)
        with self.assertRaisesRegex(ValueError, "OS ABI"):
            check.elf_details(self.recipe[:7] + b"\0" + self.recipe[8:], 4096)

    def test_the_command_line(self):
        path = Path(self.tmp.name) / "recipe"
        ok = subprocess.run([sys.executable, "-B", str(HERE / "check.py"), "--stack", "4096", str(path)],
                            capture_output=True, text=True)
        self.assertEqual(ok.returncode, 0, ok.stderr)
        bad = subprocess.run([sys.executable, "-B", str(HERE / "check.py"), "--stack", "4096", str(path),
                              str(Path(self.tmp.name) / "default")], capture_output=True, text=True)
        self.assertEqual(bad.returncode, 1)
        self.assertIn("default: refused", bad.stderr)
        self.assertEqual(subprocess.run([sys.executable, "-B", str(HERE / "check.py"), str(path)],
                                        capture_output=True).returncode, 2)


if __name__ == "__main__":
    unittest.main()
