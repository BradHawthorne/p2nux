# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""tools/release.py: the three regions in one UF2 at the stub's addresses, each input refused where the ROM or the
stub would refuse it, and a file that differs from its manifest by one byte caught. The ROM taking the file is
settled on the board (docs/release.md)."""
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import release  # noqa: E402

uf2 = release.uf2


def stub(n=8192):
    data = bytearray(b"\x5a" * n)
    struct.pack_into("<I", data, 0x110, release.IMAGE_DEF_START)
    return bytes(data)


def slot(payload, flags=0):
    return struct.pack("<I", len(payload) | flags) + payload


def image(n=4096, in_place=True):
    return slot(bytes((i * 13) & 0xFF for i in range(n)), release.IMAGE_IN_PLACE if in_place else 0)


def userland(n=1024):
    return slot(b"-rom1fs-" + bytes(n - 8))


class Release(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.d = Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def files(self, s=None, i=None, u=None):
        for name, data in (("stub.bin", s or stub()), ("Image.flash", i or image()), ("userland.slot", u or userland())):
            (self.d / name).write_bytes(data)
        return {"stub": self.d / "stub.bin", "image": self.d / "Image.flash", "userland": self.d / "userland.slot"}

    def test_the_three_regions_land_at_the_stubs_addresses(self):
        inputs = self.files()
        rec, man = release.build(self.d / "r.uf2", inputs)
        page_map = uf2.image(uf2.read((self.d / "r.uf2").read_bytes()))
        for name, addr in (("stub", 0x10000000), ("image", 0x10100000), ("userland", 0x10900000)):
            data = inputs[name].read_bytes()
            self.assertEqual(release.region_bytes(page_map, addr, len(data)), data, name)
        self.assertEqual(json.loads(man.read_text())["regions"][1]["in_place"], True)
        self.assertEqual([r["sha256"] for r in rec["regions"]],
                         [release.sha(inputs[n].read_bytes()) for n in ("stub", "image", "userland")])

    def test_the_image_digest_is_the_one_the_stub_measures(self):
        # image_hash.c hashes the slot's length word and payload: the bytes of Image.flash, flag bit included
        inputs = self.files()
        rec, _ = release.build(self.d / "r.uf2", inputs)
        self.assertEqual(rec["regions"][1]["sha256"], release.sha(inputs["image"].read_bytes()))

    def test_check_passes_a_good_file_and_catches_one_changed_byte(self):
        release.build(self.d / "r.uf2", self.files())
        release.main(["check", str(self.d / "r.uf2")])
        rec = json.loads((self.d / "r.json").read_text())
        data = bytearray((self.d / "r.uf2").read_bytes())
        data[32 + 600] ^= 1                             # the second block's payload: the stub
        with self.assertRaises(release.ReleaseError):
            release.check_file(bytes(data), rec["regions"])

    def test_the_manifest_names_its_inputs_without_their_paths(self):
        rec, _ = release.build(self.d / "r.uf2", self.files())
        for r in rec["regions"]:
            self.assertNotIn("/", r["input"])
        self.assertNotIn(str(self.d), (self.d / "r.json").read_text())

    def test_a_page_no_region_accounts_for_is_refused(self):
        rec, _ = release.build(self.d / "r.uf2", self.files())
        segs = [(int(r["address"], 16), (self.d / r["input"]).read_bytes()) for r in rec["regions"]]
        extra = uf2.write(uf2.pages(segs + [(0x10f00000, b"\x00" * 256)]))
        with self.assertRaises(release.ReleaseError):
            release.check_file(extra, rec["regions"])

    def test_inputs_the_rom_or_the_stub_would_refuse(self):
        cases = {
            "stub into the kernel's slot": dict(s=stub(0x100000 + 4)),
            "stub without IMAGE_DEF": dict(s=b"\x5a" * 8192),
            "image length past its file": dict(i=struct.pack("<I", 8192 | release.IMAGE_IN_PLACE) + bytes(4096)),
            "image length not whole words": dict(i=struct.pack("<I", 4094) + bytes(4094)),
            "image too short": dict(i=slot(bytes(32))),
            "userland not a romfs": dict(u=slot(bytes(1024))),
            "userland past 4 MiB": dict(u=slot(b"-rom1fs-" + bytes(4 * 1024 * 1024))),
        }
        for what, kw in cases.items():
            with self.subTest(what), self.assertRaises(release.ReleaseError):
                release.build(self.d / f"{len(what)}.uf2", self.files(**kw))

    def test_a_copied_image_slot_is_taken_and_recorded(self):
        rec, _ = release.build(self.d / "r.uf2", self.files(i=image(in_place=False)))
        self.assertEqual(rec["regions"][1]["in_place"], False)

    def test_an_existing_file_is_not_overwritten(self):
        inputs = self.files()
        release.build(self.d / "r.uf2", inputs)
        with self.assertRaises(release.ReleaseError):
            release.build(self.d / "r.uf2", inputs)


if __name__ == "__main__":
    unittest.main()
