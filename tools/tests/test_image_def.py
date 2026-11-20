# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""boot/stub/image_def.h, compiled on the host: the five words equal the datasheet's smallest Arm image definition
(build 80d627281ed5, 5.9.5.1, Table 503), and they decode as a valid block by the rules of 5.9.1 (Table 487): the
start marker, items that end where the next begins, a LAST item giving the items' words, the end marker. This
catches our slips; the ROM booting the image settles it, at the stub's step 2."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

HEADER = Path(__file__).resolve().parents[2] / "boot/stub/image_def.h"

HARNESS = r"""
#include <stdio.h>
#include <stdint.h>
#include "image_def.h"
static const uint32_t words[] = IMAGE_DEF_WORDS;
int main(void)
{
	for (unsigned i = 0; i < sizeof(words) / sizeof(words[0]); i++)
		printf("%08x\n", (unsigned)words[i]);
	return 0;
}
"""

TABLE_503 = [0xFFFFDED3, 0x10210142, 0x000001FF, 0x00000000, 0xAB123579]


def words():
    cc = shutil.which("cc") or shutil.which("gcc")
    if cc is None:
        raise unittest.SkipTest("no host C compiler")
    with tempfile.TemporaryDirectory() as d:
        src, exe = Path(d) / "h.c", Path(d) / "h"
        src.write_text(HARNESS)
        subprocess.run([cc, "-std=c99", "-Wall", "-Wextra", "-Werror", "-I", str(HEADER.parent), str(src), "-o",
                        str(exe)], check=True)
        out = subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.split()
    return [int(w, 16) for w in out]


class ImageDef(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.words = words()

    def test_the_words_equal_table_503(self):
        self.assertEqual(self.words, TABLE_503)

    def test_the_words_decode_as_one_valid_block(self):
        w = self.words
        self.assertEqual(w[0], 0xFFFFDED3)
        i, items = 1, []
        while True:
            first = w[i] & 0xFF
            two_byte_size = bool(first & 0x80)
            size = (w[i] >> 8) & (0xFFFF if two_byte_size else 0xFF)
            items.append((first & 0x7F, two_byte_size, size, w[i] >> 16 if not two_byte_size else None))
            if first == 0xFF:                                   # LAST: its size is every item before it, in words
                self.assertEqual(size, i - 1)
                i += 1
                break
            self.assertGreater(size, 0)
            i += size
        self.assertEqual(w[i], 0)                               # the link: a loop of this block alone
        self.assertEqual(w[i + 1], 0xAB123579)
        self.assertEqual(len(w), i + 2)
        self.assertLessEqual(len(w) * 4, 384)                   # the ROM ignores a larger IMAGE_DEF (5.9.1)
        kind, _, _, flags = items[0]
        self.assertEqual(kind, 0x42)                            # the first item gives the block its type
        self.assertEqual((flags & 0xF, (flags >> 4) & 3, (flags >> 8) & 7, (flags >> 12) & 7, flags >> 15),
                         (1, 2, 0, 1, 0))                       # exe, Secure, Arm, RP2350, no try-before-you-buy


if __name__ == "__main__":
    unittest.main()
