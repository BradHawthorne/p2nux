# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""tools/userland.py: the userland's slot from userspace/build.sh's programs.

Without the cross toolchain: the slot's framing and bounds, and the tree's layout. With it: userspace/build.sh run
twice, into two directories, gives the same slot byte for byte; every program in it passed the gate; the romfs reads
back to the programs that were built, every /bin link names /init, and every command /init answers to has its link.
"""
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

TOOLS = Path(__file__).resolve().parents[1]
REPO = TOOLS.parent
sys.path.insert(0, str(TOOLS))
from bench import paths  # noqa: E402

spec = importlib.util.spec_from_file_location("userland", TOOLS / "userland.py")
userland = importlib.util.module_from_spec(spec)
spec.loader.exec_module(userland)


class Framing(unittest.TestCase):
    def test_the_length_word_then_the_romfs_padded_to_words(self):
        for n in (16, 17, 1024):
            blob = userland.slot(b"\1" * n)
            self.assertEqual(struct.unpack_from("<I", blob)[0], (n + 3) & ~3)
            self.assertEqual(userland.unslot(blob), b"\1" * n + b"\0" * (-n % 4))
        with self.assertRaises(ValueError):
            userland.slot(b"\0" * (userland.MAP_BYTES + 4))
        with self.assertRaises(ValueError):
            userland.unslot(b"\xff" * 16)

    def test_the_slot_is_the_stubs_and_the_map_the_device_trees(self):
        stub = (REPO / "boot/stub/boot_map.h").read_text()
        self.assertIn(f"#define P2NUX_FLASH_INITRD_ADDR {userland.SLOT_ADDR:#010x}u", stub)
        dts = (REPO / "kernel/files/arch/arm/boot/dts/fruitjam-minimal.dts").read_text()
        self.assertIn(f"reg = <{userland.SLOT_ADDR + 4:#010x} {userland.MAP_BYTES:#010x}>;", dts)
        self.assertIn("root=mtd:userland rootfstype=romfs init=/init", dts)

    def test_every_command_init_answers_to_has_a_link(self):
        src = (REPO / "userspace/fruitjam/p2sh.c").read_text()
        names = re.search(r"static const char names\[\] = ((?:\s*\"[^\"]*\")+);", src).group(1)
        owned = set("".join(re.findall(r"\"([^\"]*)\"", names)).replace("\\0", " ").split())
        self.assertEqual(owned - set(userland.COMMANDS), {"export", "history", "jobs", "fg", "bg"})
        self.assertEqual(set(userland.COMMANDS) - owned, set())


@unittest.skipUnless(shutil.which(paths.cross_prefix() + "gcc"),
                     f"needs the cross toolchain ({paths.cross_prefix()}gcc)")
class Built(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.out = [Path(cls.tmp.name) / name for name in ("one", "second-build")]
        for out in cls.out:
            subprocess.run(["sh", str(REPO / "userspace/build.sh"), str(out)], check=True, capture_output=True,
                           env={**os.environ, "CROSS_COMPILE": paths.cross_prefix()})

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def test_two_builds_give_the_same_bytes(self):
        a, b = (out / "userland.slot" for out in self.out)
        self.assertEqual(a.read_bytes(), b.read_bytes())
        self.assertNotIn(str(self.out[0]).encode(), a.read_bytes(), "no build path enters the image")

    def test_the_slot_reads_back_to_the_programs(self):
        out = self.out[0]
        tree = userland.romfs.read(userland.unslot((out / "userland.slot").read_bytes()))
        self.assertEqual(tree["/init"]["data"], (out / "init/init").read_bytes())
        self.assertEqual(tree["/init"]["mode"], 0o755)
        for app in userland.APPS:
            self.assertEqual(tree[f"/bin/{app}"]["data"], (out / f"shell-apps/bin/{app}").read_bytes(), app)
        links = {p: r["target"] for p, r in tree.items() if r["kind"] == "symlink" and p.startswith("/bin/")}
        self.assertEqual(set(links.values()), {"/init"})
        self.assertEqual(set(links) | {f"/bin/{a}" for a in userland.APPS},
                         {f"/bin/{c}" for c in set(userland.COMMANDS) | set(userland.APPS)})
        self.assertEqual(tree["/dev/console"]["dev"], (5, 1))
        self.assertEqual(tree["/home"]["target"], "/mnt/home")

    def test_the_manifest(self):
        manifest = json.loads((self.out[0] / "userland.json").read_text())
        blob = (self.out[0] / "userland.slot").read_bytes()
        self.assertEqual(manifest["slot_sha256"], userland.sha(blob))
        self.assertEqual(manifest["romfs_sha256"], userland.sha((self.out[0] / "userland.romfs").read_bytes()))
        programs = manifest["programs"]
        self.assertEqual(set(programs), {"/init"} | {f"/bin/{a}" for a in userland.APPS + userland.NET_APPS})
        self.assertEqual(programs["/init"]["stack"], 8192)
        for a in userland.NET_APPS:
            self.assertEqual(programs[f"/bin/{a}"]["stack"], userland.NET_STACK, a)
        for name, row in programs.items():
            self.assertEqual(row["static_fixups"], row["writable_static_fixups"], name)

    def test_a_program_that_fails_the_gate_is_not_packed(self):
        with tempfile.TemporaryDirectory() as d:
            shutil.copytree(self.out[0] / "init", Path(d) / "init")
            shutil.copytree(self.out[0] / "shell-apps", Path(d) / "shell-apps")
            bad = Path(d) / "shell-apps/bin/head"
            data = bytearray(bad.read_bytes())
            data[7] = 0                                       # not the FDPIC OS ABI
            bad.write_bytes(bytes(data))
            r = subprocess.run([sys.executable, "-B", str(TOOLS / "userland.py"), "pack", d, str(Path(d) / "s")],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 1)
            self.assertIn("/bin/head", r.stderr)
            self.assertFalse((Path(d) / "s").exists())


if __name__ == "__main__":
    unittest.main()
