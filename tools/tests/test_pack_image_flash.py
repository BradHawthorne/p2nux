# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""tools/pack-image-flash.py: the kernel's slot as boot/stub/flash_image.c reads it."""
import importlib.util
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import unittest

TOOLS = Path(__file__).resolve().parents[1]
REPO = TOOLS.parent
spec = importlib.util.spec_from_file_location("pack_image_flash", TOOLS / "pack-image-flash.py")
pif = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pif)


class Slot(unittest.TestCase):
    def test_the_length_word_then_the_image_padded_to_words(self):
        for n in (64, 65, 66, 67, 68, 1000):
            with self.subTest(bytes=n):
                data = bytes(i & 255 for i in range(n))
                blob = pif.pack(data)
                (word,) = struct.unpack_from("<I", blob)
                self.assertEqual(word, (n + 3) & ~3)
                self.assertEqual(blob[4:4 + n], data)
                self.assertEqual(blob[4 + n:], b"\0" * (-n % 4))

    def test_in_place_sets_the_top_bit(self):
        (word,) = struct.unpack_from("<I", pif.pack(b"\1" * 100, in_place=True))
        self.assertEqual(word, 0x80000000 | 100)

    def test_the_stubs_bounds(self):
        with self.assertRaises(ValueError):
            pif.pack(b"\1" * 60)
        with self.assertRaises(ValueError):
            pif.pack(b"\1" * (pif.IMAGE_MAX + 4))
        pif.pack(b"\1" * pif.IMAGE_MAX)

    def test_the_constants_are_the_stubs(self):
        """the stub's boot_map.h is the owner of the slot's numbers; this tool's copies match them"""
        text = (REPO / "boot/stub/boot_map.h").read_text()
        define = dict(re.findall(r"#define (P2NUX_\w+)\s+(0x[0-9a-fA-F]+)u", text))
        self.assertEqual(int(define["P2NUX_IMAGE_IN_PLACE"], 16), pif.IMAGE_IN_PLACE)
        image, initrd = int(define["P2NUX_FLASH_IMAGE_ADDR"], 16), int(define["P2NUX_FLASH_INITRD_ADDR"], 16)
        self.assertEqual(initrd - image - 4, pif.SLOT_ROOM)
        psram = int(define["P2NUX_PHYS_OFFSET"], 16) + 8 * 1024 * 1024 - int(define["P2NUX_KERNEL_PSRAM"], 16)
        self.assertEqual(psram, pif.PSRAM_ROOM)
        self.assertIn("#define P2NUX_IMAGE_MIN        64u", text)

    def test_the_command_line(self):
        with tempfile.TemporaryDirectory() as d:
            image = Path(d) / "xipImage"
            image.write_bytes(b"\2" * 130)
            r = subprocess.run([sys.executable, "-B", str(TOOLS / "pack-image-flash.py"), str(image), "--in-place"],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual((Path(d) / "Image.flash").read_bytes(), pif.pack(image.read_bytes(), True))
            r = subprocess.run([sys.executable, "-B", str(TOOLS / "pack-image-flash.py"), str(Path(d) / "none")],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 1)

    def test_a_tracked_file_is_never_overwritten(self):
        with tempfile.TemporaryDirectory() as d:
            subprocess.run(["git", "init", "-q", d], check=True)
            out = Path(d) / "Image.flash"
            out.write_bytes(b"evidence")
            subprocess.run(["git", "-C", d, "add", "Image.flash"], check=True)
            image = Path(d) / "Image"
            image.write_bytes(b"\3" * 64)
            r = subprocess.run([sys.executable, "-B", str(TOOLS / "pack-image-flash.py"), str(image)],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 1)
            self.assertIn("refusing", r.stderr)
            self.assertEqual(out.read_bytes(), b"evidence")


if __name__ == "__main__":
    unittest.main()
