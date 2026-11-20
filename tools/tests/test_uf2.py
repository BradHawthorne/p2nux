# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""tools/uf2.py: blocks laid out as the UF2 specification's table says (README.md at 90e9741f), held to the RP2350
ROM's rules (datasheet build 80d627281ed5, 5.5.2 and 5.5.3), and read back. With picotool on the host ($PICOTOOL or
on PATH), the same input is converted by both and the files differ only in pad bytes: ours are 0xff, as erased flash
holds them. These tests catch our own slips; the ROM taking the file is settled on the board, at the stub's step 2."""
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import uf2  # noqa: E402

BASE = 0x10000000


def header(blk):
    return struct.unpack_from("<8I", blk, 0)


class Layout(unittest.TestCase):
    def test_one_page_is_one_block_laid_out_as_the_specification_says(self):
        payload = bytes(range(256))
        out = uf2.write(uf2.pages([(BASE, payload)]))
        self.assertEqual(len(out), 512)
        self.assertEqual(header(out), (0x0A324655, 0x9E5D5157, 0x2000, BASE, 256, 0, 1, 0xE48BFF59))
        self.assertEqual(out[32:288], payload)
        self.assertEqual(out[288:508], bytes(220))                  # the data area padded with zeros
        self.assertEqual(struct.unpack_from("<I", out, 508), (0x0AB16F30,))

    def test_a_partial_last_page_is_padded_as_erased_flash(self):
        data = bytes((i * 7) & 0xFF for i in range(600))
        blocks = uf2.read(uf2.write(uf2.pages([(BASE, data)])))
        self.assertEqual([(b["addr"], b["number"], b["total"]) for b in blocks],
                         [(BASE, 0, 3), (BASE + 256, 1, 3), (BASE + 512, 2, 3)])
        self.assertEqual(blocks[2]["payload"], data[512:] + b"\xff" * 168)

    def test_segments_in_one_file_are_numbered_in_address_order(self):
        slot = bytes(300)
        stub = bytes(range(256)) * 2
        blocks = uf2.read(uf2.write(uf2.pages([(BASE + 0x100000, slot), (BASE, stub)])))
        self.assertEqual([b["addr"] for b in blocks], [BASE, BASE + 256, BASE + 0x100000, BASE + 0x100100])
        self.assertEqual([b["number"] for b in blocks], [0, 1, 2, 3])
        self.assertEqual({b["total"] for b in blocks}, {4})

    def test_two_segments_sharing_a_page_are_merged(self):
        pm = uf2.pages([(BASE, b"\x01" * 100), (BASE + 0x100, b"\x02" * 10)])
        self.assertEqual(pm[BASE], b"\x01" * 100 + b"\xff" * 156)
        with self.assertRaisesRegex(uf2.Uf2Error, "page"):
            uf2.pages([(BASE + 100, b"\x02")])                         # every segment starts on a page

    def test_refusals(self):
        for segs, why in (([(BASE, b"")], "empty"),
                          ([(BASE + 1, b"x")], "page"),
                          ([(BASE - 256, b"x")], "outside"),
                          ([(BASE + 16 * 1024 * 1024 - 256, b"x" * 257)], "outside"),
                          ([(BASE, b"x" * 300), (BASE + 256, b"y")], "overlap")):
            with self.subTest(why=why), self.assertRaisesRegex(uf2.Uf2Error, why):
                uf2.pages(segs)
        with self.assertRaises(uf2.Uf2Error):
            uf2.write({})

    def test_a_round_trip_returns_the_pages(self):
        pm = uf2.pages([(BASE, os.urandom(1000)), (BASE + 0x900000, os.urandom(4096))])
        self.assertEqual(uf2.image(uf2.read(uf2.write(pm))), pm)

    def test_read_refuses_what_the_rom_would(self):
        good = uf2.write(uf2.pages([(BASE, bytes(256))]))
        bad = {
            "magic": good[:4] + b"\0\0\0\0" + good[8:],
            "family": good[:28] + struct.pack("<I", 0xE48BFF56) + good[32:],       # rp2040's
            "payload": good[:16] + struct.pack("<I", 476) + good[20:],
            "outside": good[:12] + struct.pack("<I", 0x20000000) + good[16:],
            "of": good[:20] + struct.pack("<I", 1) + good[24:],
            "512": good[:511],
        }
        for why, data in bad.items():
            with self.subTest(why=why), self.assertRaisesRegex(uf2.Uf2Error, why):
                uf2.read(data)


class AbsBlock(unittest.TestCase):
    def test_the_e10_block_comes_first_and_carries_the_ignore_extension(self):
        pm = uf2.pages([(BASE, bytes(512))])
        blocks = uf2.read(uf2.write(pm, abs_block=True))
        first = blocks[0]
        self.assertEqual((first["addr"], first["number"], first["total"], first["family"], first["flags"]),
                         (0x10FFFF00, 0, 2, 0xE48BFF57, 0xA000))
        self.assertEqual(first["extension"], struct.pack("<2I", 0x9957E304, 0))
        self.assertEqual(first["payload"], b"\xff" * 256)                 # an A2 ROM programs nothing
        self.assertEqual(uf2.image(blocks), pm)                            # the image's own numbering is untouched

    def test_it_refuses_to_overwrite_the_image_s_last_page(self):
        with self.assertRaisesRegex(uf2.Uf2Error, "abs-block"):
            uf2.write(uf2.pages([(0x10FFFF00, b"x")]), abs_block=True)


def tiny_elf(segments):
    """An ELF32 Arm executable with one PT_LOAD per (paddr, bytes), vaddr deliberately different."""
    phoff, phent = 52, 32
    body_off = phoff + phent * len(segments)
    eh = b"\x7fELF" + bytes([1, 1, 1]) + bytes(9) + struct.pack(
        "<HHIIIIIHHHHHH", 2, 40, 1, 0, phoff, 0, 0x5000200, 52, phent, len(segments), 40, 0, 0)
    phs, bodies, off = b"", b"", body_off
    for paddr, data in segments:
        phs += struct.pack("<8I", 1, off, 0x20000000 + off, paddr, len(data), len(data), 5, 4)
        bodies += data
        off += len(data)
    return eh + phs + bodies


class Elf(unittest.TestCase):
    def test_load_segments_are_placed_at_their_physical_addresses(self):
        a, b = os.urandom(300), os.urandom(40)
        segs = uf2.elf_segments(tiny_elf([(BASE, a), (BASE + 0x200, b)]))
        self.assertEqual(segs, [(BASE, a), (BASE + 0x200, b)])

    def test_not_an_arm_elf(self):
        with self.assertRaises(uf2.Uf2Error):
            uf2.elf_segments(b"\x7fELF\x02\x01" + bytes(60))


class Picotool(unittest.TestCase):
    """The oracle: picotool's `uf2 convert`, when the host has it."""

    @classmethod
    def setUpClass(cls):
        cls.tool = os.environ.get("PICOTOOL") or shutil.which("picotool")
        if not cls.tool:
            raise unittest.SkipTest("no picotool ($PICOTOOL or on PATH)")

    def convert(self, data, *extra):
        with tempfile.TemporaryDirectory() as d:
            src, out = Path(d) / "a.bin", Path(d) / "a.uf2"
            src.write_bytes(data)
            subprocess.run([self.tool, "uf2", "convert", "--quiet", str(src), str(out), "--family", "rp2350-arm-s",
                            *extra], check=True)
            return out.read_bytes()

    def same_but_pad(self, theirs, ours, pad_theirs):
        self.assertEqual(len(theirs), len(ours))
        for i in range(0, len(ours), 512):
            self.assertEqual(theirs[i:i + 32], ours[i:i + 32], f"block {i // 512}'s header")
            for j in range(i + 32, i + 512):
                if theirs[j] != ours[j]:
                    self.assertEqual((theirs[j], ours[j]), (pad_theirs, 0xFF), f"byte {j}")

    def test_the_same_blocks_as_picotool(self):
        data = os.urandom(1000)
        ours = uf2.write(uf2.pages([(BASE, data)]))
        self.same_but_pad(self.convert(data), ours, 0x00)

    def test_the_same_e10_block_as_picotool(self):
        data = os.urandom(512)
        ours = uf2.write(uf2.pages([(BASE, data)]), abs_block=True)
        theirs = self.convert(data, "--abs-block")
        self.same_but_pad(theirs[:512], ours[:512], 0xEF)
        self.assertEqual(theirs[512:], ours[512:])


if __name__ == "__main__":
    unittest.main()
