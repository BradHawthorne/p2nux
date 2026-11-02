# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Bradley Hawthorne
"""tools/kernel-tree.py create and sync: a tree is the pinned archive, the layers in order and the owned files."""
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile
import unittest

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
import bench  # noqa: E402

KT = bench.load_tool("kernel_tree", "kernel-tree.py")


def diff(before, after, name):
    with tempfile.TemporaryDirectory() as tmp:
        run = lambda *a: subprocess.run(["git", "-C", tmp, *a], check=True, capture_output=True).stdout
        run("init", "-q")
        run("config", "user.email", "t@t")
        run("config", "user.name", "t")
        (Path(tmp) / name).parent.mkdir(parents=True, exist_ok=True)
        (Path(tmp) / name).write_text(before)
        run("add", "-A")
        run("commit", "-q", "-m", "a")
        (Path(tmp) / name).write_text(after)
        return run("diff", "--full-index")


class Tree(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        root = Path(self.tmp.name)
        self.repo, self.build = root / "repo", root / "build"
        for d in ("kernel/tree", "kernel/layers", "src"):
            (self.repo / d).mkdir(parents=True)
        self.build.mkdir()
        archive = self.build / "linux-9.9.tar.xz"
        with tarfile.open(archive, "w:xz") as tf:
            for rel, body in (("Makefile", "all:\n"), ("init/main.c", "int a;\nint b;\n")):
                info = tarfile.TarInfo(f"linux-9.9/{rel}")
                info.size = len(body)
                tf.addfile(info, io.BytesIO(body.encode()))
        pin = {"archive": "~/p2linux-build/linux-9.9.tar.xz", "sha256": KT.file_sha(archive)}
        (self.repo / "kernel/tree/linux-9.9.pin.json").write_text(json.dumps(pin))
        (self.repo / "kernel/layers/01-a.patch").write_bytes(diff("int a;\nint b;\n", "int a;\nint B;\n", "init/main.c"))
        (self.repo / "kernel/layers/series.json").write_text(json.dumps({"layers": [{"name": "01-a"}]}))
        (self.repo / "src/ours.c").write_text("int ours;\r\n")
        (self.repo / "kernel/tree/owned-files.json").write_text(json.dumps(
            {"files": [{"source": "src/ours.c", "destination": "drivers/ours.c", "mode": "0644"}]}))
        self.saved = {k: getattr(KT, k) for k in ("REPO", "TREE_DIR", "OWNED")}
        KT.REPO, KT.TREE_DIR, KT.OWNED = self.repo, self.repo / "kernel/tree", self.repo / "kernel/tree/owned-files.json"
        self.env = os.environ.get("P2NUX_BUILD")
        os.environ["P2NUX_BUILD"] = str(self.build)

    def tearDown(self):
        for k, v in self.saved.items():
            setattr(KT, k, v)
        if self.env is None:
            os.environ.pop("P2NUX_BUILD", None)
        else:
            os.environ["P2NUX_BUILD"] = self.env
        self.tmp.cleanup()

    def create(self, dest):
        KT.cmd_create(type("A", (), {"dest": str(dest), "commit": None})())

    def test_a_tree_is_the_archive_the_layers_and_the_owned_files(self):
        tree = self.build / "tree"
        self.create(tree)
        self.assertEqual((tree / "init/main.c").read_text(), "int a;\nint B;\n")
        self.assertEqual((tree / "drivers/ours.c").read_bytes(), b"int ours;\n")   # installed with LF
        self.assertEqual((tree / ".p2nux-owned").read_text(), "drivers/ours.c\n")

    def test_create_refuses_an_existing_tree_and_a_changed_archive(self):
        tree = self.build / "tree"
        tree.mkdir()
        with self.assertRaises(SystemExit):
            self.create(tree)
        with open(self.build / "linux-9.9.tar.xz", "ab") as f:
            f.write(b"\0")
        with self.assertRaises(SystemExit) as stop:
            self.create(self.build / "other")
        self.assertIn("!= pinned", str(stop.exception))

    def test_sync_installs_a_changed_owned_file_and_removes_a_dropped_one(self):
        tree = self.build / "tree"
        self.create(tree)
        (self.repo / "src/ours.c").write_text("int ours2;\n")
        self.assertEqual(KT.install_owned(tree, check_only=True), ["drivers/ours.c"])
        KT.install_owned(tree)
        self.assertEqual((tree / "drivers/ours.c").read_text(), "int ours2;\n")
        (self.repo / "kernel/tree/owned-files.json").write_text(json.dumps({"files": []}))
        self.assertEqual(KT.install_owned(tree), ["removed drivers/ours.c"])
        self.assertFalse((tree / "drivers/ours.c").exists())


class Repository(unittest.TestCase):
    def test_one_pin_and_every_identity_has_its_config(self):
        self.assertTrue(KT.pin_rel().startswith("kernel/tree/linux-"))
        for ident in sorted(KT.IDENT.glob("*.json")):
            spec = json.loads(ident.read_text())
            self.assertTrue((KT.REPO / spec["config"]).is_file(), ident.name)
            self.assertIn("image_sha256", spec["expect"], ident.name)


if __name__ == "__main__":
    unittest.main()
