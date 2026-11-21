# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""tools/romfs.py: a romfs image held to Linux's format (Documentation/filesystems/romfs.rst, fs/romfs/super.c).

A cpio made here, of every kind a userland holds, is converted and read back: each file's bytes, each link's target
and each device's numbers survive; the checksums are the ones the kernel and genromfs check; the layout is the one
romfs_fill_super() and romfs_iget() read; only what romfs cannot say may differ, and only where named."""
import importlib.util
from pathlib import Path
import stat
import struct
import subprocess
import sys
import tempfile
import unittest

TOOLS = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("romfs", TOOLS / "romfs.py")
romfs = importlib.util.module_from_spec(spec)
spec.loader.exec_module(romfs)


def newc(entries):
    """a newc cpio of (name, mode, data, (major, minor)), as Linux's usr/gen_init_cpio writes one"""
    out = bytearray()
    for inode, (name, mode, data, dev) in enumerate(entries + [("TRAILER!!!", 0, b"", (0, 0))], 1):
        encoded = name.encode() + b"\0"
        values = (inode, mode, 0, 0, 2 if stat.S_ISDIR(mode) else 1, 0, len(data), 0, 0, dev[0], dev[1],
                  len(encoded), 0)
        out += b"070701" + b"".join(b"%08x" % v for v in values) + encoded
        out += b"\0" * (-len(out) % 4) + data
        out += b"\0" * (-len(out) % 4)
    return bytes(out + b"\0" * (-len(out) % 512))


ENTRIES = [("dev", stat.S_IFDIR | 0o755, b"", (0, 0)), ("dev/console", stat.S_IFCHR | 0o600, b"", (5, 1)),
           ("init", stat.S_IFREG | 0o755, bytes(range(256)) * 37, (0, 0)),
           ("bin", stat.S_IFDIR | 0o755, b"", (0, 0)), ("bin/sh", stat.S_IFLNK | 0o777, b"/init", (0, 0)),
           ("bin/a-name-of-exactly-fifteen", stat.S_IFREG | 0o755, b"x" * 17, (0, 0)),
           ("etc", stat.S_IFDIR | 0o755, b"", (0, 0)), ("etc/passwd", stat.S_IFREG | 0o644, b"root:x:0:0\n", (0, 0)),
           ("etc/empty", stat.S_IFREG | 0o644, b"", (0, 0)),
           ("tmp", stat.S_IFDIR | 0o1777, b"", (0, 0)), ("home", stat.S_IFLNK | 0o777, b"/mnt/home", (0, 0))]
CPIO = newc(ENTRIES)


def image_of(cpio=CPIO, align=16):
    root, lossy = romfs.tree_from_cpio(romfs.parse_newc(cpio))
    return romfs.build(root, "p2nux", align), lossy


class Format(unittest.TestCase):
    def test_every_file_link_and_device_survives(self):
        image, _ = image_of()
        got = romfs.read(image)
        for path, mode, _, _, _, rmaj, rmin, body in romfs.parse_newc(CPIO):
            row = got["/" + path]
            if stat.S_ISREG(mode):
                self.assertEqual((row["kind"], row["data"]), ("file", body), path)
                self.assertEqual(row["mode"] & 0o111 != 0, mode & 0o111 != 0, path)
            elif stat.S_ISLNK(mode):
                self.assertEqual((row["kind"], row["target"]), ("symlink", body.decode()), path)
            elif stat.S_ISCHR(mode):
                self.assertEqual((row["kind"], row["dev"], row["mode"]), ("chr", (rmaj, rmin), 0o600), path)
            else:
                self.assertEqual(row["kind"], "dir", path)
        self.assertEqual(len(got), len(ENTRIES))

    def test_the_checksums_are_the_ones_linux_and_genromfs_check(self):
        image, _ = image_of()
        self.assertEqual(sum(struct.unpack(">128I", image[:512])) & 0xffffffff, 0)
        size = struct.unpack_from(">I", image, 8)[0]        # the bytes the filesystem uses; the file is whole KiB
        self.assertEqual((size % 16, len(image) % 1024, len(image) - size < 1024), (0, 0, True))
        for at in romfs.headers(bytearray(image)):
            meta = 16 + len(romfs.name_field(romfs.read_name(image, at)))
            self.assertEqual(romfs.checksum(image[at:at + meta]), 0, at)
        broken = bytearray(image)
        broken[40] ^= 1
        with self.assertRaises(ValueError):
            romfs.read(bytes(broken))

    def test_the_layout_is_the_one_the_kernel_reads(self):
        image, _ = image_of()
        self.assertEqual(image[:8], b"-rom1fs-")
        # romfs_fill_super: the root's header follows the volume name, padded to 16
        root = 16 + ((len("p2nux") + 1 + 15) & ~15)
        word, first = struct.unpack_from(">II", image, root)
        self.assertEqual(word & 7, romfs.ROMFH_DIR)
        self.assertTrue(word & romfs.ROMFH_EXEC)
        # genromfs's root: its own header is its "." entry, and its ".." is a hard link to itself
        self.assertEqual((first, romfs.read_name(image, root)), (root, "."))
        dotdot = word & ~15
        self.assertEqual((romfs.read_name(image, dotdot), struct.unpack_from(">II", image, dotdot)[0] & 7,
                          struct.unpack_from(">I", image, dotdot + 4)[0]), ("..", romfs.ROMFH_HRD, root))
        # a subdirectory's entries begin with "." and "..", hard links to it and to its parent
        bin_at = next(at for at in romfs.headers(bytearray(image)) if romfs.read_name(image, at) == "bin")
        dot = struct.unpack_from(">I", image, bin_at + 4)[0]
        self.assertEqual((romfs.read_name(image, dot), struct.unpack_from(">I", image, dot + 4)[0]), (".", bin_at))
        dotdot = struct.unpack_from(">I", image, dot)[0] & ~15
        self.assertEqual((romfs.read_name(image, dotdot), struct.unpack_from(">I", image, dotdot + 4)[0]), ("..", root))
        # every header on a 16-byte boundary, as the low 4 bits of "next" require; a device's spec is major << 16
        for at in romfs.headers(bytearray(image)):
            self.assertEqual(at % 16, 0)
        console = next(at for at in romfs.headers(bytearray(image)) if romfs.read_name(image, at) == "console")
        word, spec = struct.unpack_from(">II", image, console)
        self.assertEqual((word & 7, spec), (romfs.ROMFH_CHR, 5 << 16 | 1))

    def test_names_sort_and_their_limit(self):
        image, _ = image_of()
        bin_at = next(at for at in romfs.headers(bytearray(image)) if romfs.read_name(image, at) == "bin")
        at, names = struct.unpack_from(">I", image, bin_at + 4)[0], []
        while at:
            names.append(romfs.read_name(image, at))
            at = struct.unpack_from(">I", image, at)[0] & ~15
        self.assertEqual(names, [".", "..", "a-name-of-exactly-fifteen", "sh"])
        romfs.name_field("n" * 127)
        with self.assertRaises(ValueError):
            romfs.name_field("n" * 128)            # ROMFS_MAXFN is 128 with the terminating zero

    def test_the_same_cpio_gives_the_same_bytes(self):
        self.assertEqual(image_of()[0], image_of()[0])

    def test_align_places_every_file_on_its_boundary(self):
        for align in (16, 4096):
            with self.subTest(align=align):
                image, _ = image_of(align=align)
                files = [r for r in romfs.read(image).values() if r["kind"] == "file" and r["size"]]
                self.assertTrue(files)
                self.assertTrue(all(r["data_at"] % align == 0 for r in files))
        with self.assertRaises(ValueError):
            romfs.build(romfs.tree_from_cpio(romfs.parse_newc(CPIO))[0], align=24)


class WhatRomfsCannotKeep(unittest.TestCase):
    def test_the_sticky_tmp_and_an_owner_are_losses(self):
        _, lossy = image_of()
        self.assertEqual([p for p, _ in lossy], ["tmp"])
        owned = bytearray(newc([("f", stat.S_IFREG | 0o4755, b"x", (0, 0))]))
        owned[6 + 8 * 2:6 + 8 * 3] = b"%08x" % 1000          # its uid
        _, lossy = image_of(bytes(owned))
        self.assertEqual(sorted(why.split()[0] for _, why in lossy), ["mode", "owner"])

    def test_from_cpio_refuses_until_each_loss_is_named(self):
        with tempfile.TemporaryDirectory() as tmp:
            src, out = Path(tmp) / "u.cpio", Path(tmp) / "u.romfs"
            src.write_bytes(CPIO)
            run = [sys.executable, "-B", str(TOOLS / "romfs.py"), "from-cpio", str(src), str(out)]
            refused = subprocess.run(run, capture_output=True, text=True)
            self.assertNotEqual(refused.returncode, 0)
            self.assertIn("REFUSED: /tmp", refused.stderr)
            self.assertFalse(out.exists())
            done = subprocess.run(run + ["--lossy", "/tmp"], capture_output=True, text=True)
            self.assertEqual(done.returncode, 0, done.stderr)
            self.assertEqual(out.read_bytes(), image_of()[0])
            listed = subprocess.run([sys.executable, "-B", str(TOOLS / "romfs.py"), "list", str(out)],
                                    capture_output=True, text=True)
            self.assertEqual(listed.returncode, 0, listed.stderr)
            self.assertIn("chr      0o600         0 /dev/console", listed.stdout)


if __name__ == "__main__":
    unittest.main()
