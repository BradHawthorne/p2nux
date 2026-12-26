# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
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
from unittest import mock

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
import bench  # noqa: E402

KT = bench.load_tool("kernel_tree", "kernel-tree.py")
REAL_RUN = subprocess.run    # git still runs under the mocked build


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
        pin = {"archive": "~/p2linux-build/linux-9.9.tar.xz", "sha256": KT.file_sha(archive),
               "toolchain_bin": "~/p2linux-build/tc/bin", "cross_compile": "x-", "toolchain_version": "x-gcc 1, x-ld 1"}
        (self.repo / "kernel/tree/linux-9.9.pin.json").write_text(json.dumps(pin))
        (self.repo / "kernel/layers/01-a.patch").write_bytes(diff("int a;\nint b;\n", "int a;\nint B;\n", "init/main.c"))
        (self.repo / "kernel/layers/series.json").write_text(json.dumps({"layers": [{"name": "01-a"}]}))
        (self.repo / "src/ours.c").write_text("int ours;\r\n")
        (self.repo / "kernel/tree/owned-files.json").write_text(json.dumps(
            {"files": [{"source": "src/ours.c", "destination": "drivers/ours.c", "mode": "0644"}]}))
        (self.repo / "kernel/identities").mkdir()
        (self.repo / "kernel/identities/t.config").write_text("CONFIG_X=y\n")
        (self.repo / "kernel/identities/t.json").write_text(json.dumps(
            {"config": "kernel/identities/t.config", "expect": {"image_sha256": "0" * 64}}))
        self.saved = {k: getattr(KT, k) for k in ("REPO", "TREE_DIR", "OWNED", "IDENT")}
        KT.REPO, KT.TREE_DIR, KT.OWNED = self.repo, self.repo / "kernel/tree", self.repo / "kernel/tree/owned-files.json"
        KT.IDENT = self.repo / "kernel/identities"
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

    def create(self, dest, upto=None):
        KT.cmd_create(type("A", (), {"dest": str(dest), "commit": None, "upto": upto})())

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


    def owned(self, rows):
        (self.repo / "kernel/tree/owned-files.json").write_text(json.dumps({"files": rows}))

    def test_a_recorded_entry_that_leaves_the_tree_is_refused_and_nothing_outside_changes(self):
        tree = self.build / "tree"
        self.create(tree)
        outside = self.build / "outside.c"
        outside.write_text("keep\n")
        for entry in ("../outside.c", str(outside), "drivers/../../outside.c"):
            (tree / ".p2nux-owned").write_text(entry + "\n")
            with self.assertRaises(SystemExit, msg=entry):
                KT.install_owned(tree)
            self.assertEqual(outside.read_text(), "keep\n", entry)
        self.assertEqual((tree / "drivers/ours.c").read_text(), "int ours;\n")   # refused before any change

    def test_a_tree_record_that_is_a_symlink_is_refused_and_its_target_unchanged(self):
        tree = self.build / "tree"
        self.create(tree)
        victim = self.build / "victim.txt"
        for name in (".p2nux-owned", ".p2nux-tree", ".p2nux-manifest"):
            victim.write_text("keep\n")
            (tree / name).unlink()
            (tree / name).symlink_to(victim)
        with self.assertRaises(SystemExit):
            KT.install_owned(tree)
        with self.assertRaises(SystemExit):
            KT.tree_inputs(tree)
        with self.assertRaises(SystemExit):
            KT.record(tree, ".p2nux-manifest")
        self.assertEqual(victim.read_text(), "keep\n")

    def test_a_destination_that_leaves_the_tree_is_refused(self):
        tree = self.build / "tree"
        self.create(tree)
        (self.build / "elsewhere").mkdir()
        (tree / "linkdir").symlink_to(self.build / "elsewhere")
        for dest in ("../x.c", "/tmp/x.c", "linkdir/x.c", ".p2nux-tree", ".git/config"):
            self.owned([{"source": "src/ours.c", "destination": dest, "mode": "0644"}])
            with self.assertRaises(SystemExit, msg=dest):
                KT.install_owned(tree)
        self.assertEqual(list((self.build / "elsewhere").iterdir()), [])

    def test_two_rows_with_one_destination_are_refused(self):
        tree = self.build / "tree"
        self.create(tree)
        row = {"source": "src/ours.c", "destination": "drivers/ours.c", "mode": "0644"}
        self.owned([row, row])
        with self.assertRaises(SystemExit):
            KT.install_owned(tree)

    def test_with_upto_every_owned_row_is_still_checked_and_nothing_is_made(self):
        (self.repo / "kernel/layers/02-b.patch").write_bytes(b"")
        (self.repo / "kernel/layers/series.json").write_text(json.dumps(
            {"layers": [{"name": "01-a", "owned": ["drivers/ours.c"]}, {"name": "02-b", "owned": ["../escape.c"]}]}))
        good = {"source": "src/ours.c", "destination": "drivers/ours.c", "mode": "0644"}
        for bad in ("../escape.c", "/tmp/abs.c"):
            self.owned([good, {"source": "src/ours.c", "destination": bad, "mode": "0644"}])
            with self.assertRaises(SystemExit, msg=bad) as stop:
                self.create(self.build / "tree", upto="01-a")     # the bad row is 02-b's, past the prefix
            self.assertIn("not a plain relative path", str(stop.exception))
            self.assertFalse((self.build / "tree").exists(), bad)

    def test_a_series_entry_with_no_owned_row_is_refused(self):
        (self.repo / "kernel/layers/series.json").write_text(json.dumps(
            {"layers": [{"name": "01-a", "owned": ["drivers/ours.c", "drivers/gone.c"]}]}))
        with self.assertRaises(SystemExit) as stop:
            self.create(self.build / "tree", upto="0")
        self.assertIn("drivers/gone.c (in 01-a)", str(stop.exception))
        self.assertFalse((self.build / "tree").exists())

    def test_an_owned_mode_other_than_0644_or_0755_is_refused(self):
        for mode in ("4777", "0666", "0775", "2755", "644"):
            self.owned([{"source": "src/ours.c", "destination": "drivers/ours.c", "mode": mode}])
            with self.assertRaises(SystemExit, msg=mode) as stop:
                self.create(self.build / "tree")
            self.assertIn("mode", str(stop.exception))
            self.assertFalse((self.build / "tree").exists(), mode)
        self.owned([{"source": "src/ours.c", "destination": "drivers/ours.c", "mode": "0755"}])
        self.create(self.build / "tree")
        self.assertEqual((self.build / "tree/drivers/ours.c").stat().st_mode & 0o7777, 0o755)

    def test_a_refused_create_leaves_no_tree(self):
        (self.repo / "kernel/layers/01-a.patch").write_bytes(diff("int x;\n", "int y;\n", "init/main.c"))
        with self.assertRaises(SystemExit) as stop:
            self.create(self.build / "tree")              # extracted, then the layer does not apply
        self.assertIn("01-a.patch does not apply", str(stop.exception))
        self.assertFalse((self.build / "tree").exists())
        self.owned([{"source": "src/missing.c", "destination": "drivers/ours.c", "mode": "0644"}])
        with self.assertRaises(Exception):
            self.create(self.build / "tree")              # a source that is not there: read before anything is made
        self.assertFalse((self.build / "tree").exists())

    def test_a_missing_archive_is_refused_with_how_to_fetch_it(self):
        (self.build / "linux-9.9.tar.xz").unlink()
        with self.assertRaises(SystemExit) as stop:
            self.create(self.build / "tree")
        self.assertIn("no archive at", str(stop.exception))
        self.assertIn("curl -fL -o", str(stop.exception))
        self.assertFalse((self.build / "tree").exists())

    def test_a_source_outside_the_repository_is_refused(self):
        for source in ("../outside.c", "/etc/hostname"):
            with self.assertRaises(SystemExit, msg=source):
                KT.RepoView().read(source)

    def test_create_refuses_a_tree_inside_the_repository(self):
        with self.assertRaises(SystemExit):
            self.create(self.repo / "tree")

    def test_create_records_every_upstream_file_and_build_sees_an_edit(self):
        tree = self.build / "tree"
        self.create(tree)
        recorded = json.loads((tree / ".p2nux-manifest").read_text())
        self.assertEqual(sorted(recorded), ["Makefile", "init/main.c"])   # owned files are checked apart
        owned = {"drivers/ours.c"}
        self.assertEqual(KT.tree_changes(tree, recorded, owned, []), [])
        (tree / "init/main.c").write_text("edited\n")
        (tree / "Makefile").unlink()
        self.assertEqual(KT.tree_changes(tree, recorded, owned, []), ["Makefile (gone)", "init/main.c"])

    def test_a_tree_create_did_not_make_is_refused(self):
        bare = self.build / "bare"
        bare.mkdir()
        with self.assertRaises(SystemExit):
            KT.tree_inputs(bare)

    def build_args(self, tree, out, **kw):
        return type("A", (), dict(dict(tree=str(tree), identity="t", out=str(out), no_pins=False, jobs=1,
                                       toolchain_bin=None, dev_tree=False, no_expect=False), **kw))()

    def fake_run(self, compile_rc):
        def run(cmd, **kw):
            name = Path(cmd[0]).name
            if name == "git":
                return REAL_RUN(cmd, **kw)
            if name == "x-gcc" and "--version" in cmd:
                return subprocess.CompletedProcess(cmd, 0, "x-gcc 1\n", "")
            if name == "x-ld":
                return subprocess.CompletedProcess(cmd, 0, "x-ld 1\n", "")
            if name == "x-gcc":
                return subprocess.CompletedProcess(cmd, 0, "", "")
            if name == "make":
                return subprocess.CompletedProcess(cmd, 0 if "olddefconfig" in cmd else compile_rc, "", "")
            raise AssertionError(cmd)
        return run

    def test_an_occupied_run_directory_is_refused(self):
        tree, out = self.build / "tree", self.build / "out"
        self.create(tree)
        out.mkdir()
        (out / "RESULT.json").write_text('{"matches_expected": true}\n')
        with self.assertRaises(SystemExit) as stop:
            KT.cmd_build(self.build_args(tree, out))
        self.assertIn("already holds a run", str(stop.exception))
        self.assertEqual((out / "RESULT.json").read_text(), '{"matches_expected": true}\n')

    def test_an_out_that_is_a_file_is_refused_as_one(self):
        tree, out = self.build / "tree", self.build / "out"
        self.create(tree)
        out.write_text("keep\n")
        with self.assertRaises(SystemExit) as stop:
            KT.cmd_build(self.build_args(tree, out))
        self.assertIn("is not a directory", str(stop.exception))
        self.assertEqual(out.read_text(), "keep\n")

    def test_a_failed_build_records_its_failure(self):
        tree, out = self.build / "tree", self.build / "out"
        self.create(tree)
        (tree / ".config").write_text("CONFIG_X=y\n")     # olddefconfig, mocked, leaves the identity's config
        with mock.patch.object(KT.subprocess, "run", side_effect=self.fake_run(compile_rc=1)):
            with self.assertRaises(SystemExit):
                KT.cmd_build(self.build_args(tree, out))
        result = json.loads((out / "RESULT.json").read_text())
        self.assertEqual((result["status"], result["stage"], result["matches_expected"]), ("failed", "compile", False))

    def test_an_edited_tree_is_refused_unless_built_as_a_dev_tree(self):
        tree = self.build / "tree"
        self.create(tree)
        (tree / "init/main.c").write_text("edited\n")
        with self.assertRaises(SystemExit) as stop:
            KT.cmd_build(self.build_args(tree, self.build / "out1"))
        self.assertIn("differ from what create recorded", str(stop.exception))
        self.assertEqual(json.loads((self.build / "out1/RESULT.json").read_text())["stage"], "tree")
        with mock.patch.object(KT.subprocess, "run", side_effect=self.fake_run(compile_rc=1)):
            with self.assertRaises(SystemExit):
                KT.cmd_build(self.build_args(tree, self.build / "out2", dev_tree=True))
        result = json.loads((self.build / "out2/RESULT.json").read_text())
        self.assertEqual((result["tree_verified"], result["tree_changed"]), (False, ["init/main.c"]))

    def test_layer_0_is_the_archive_with_no_layer_and_no_owned_file(self):
        tree = self.build / "tree"
        self.create(tree, upto="0")
        self.assertEqual((tree / "init/main.c").read_text(), "int a;\nint b;\n")
        self.assertFalse((tree / "drivers/ours.c").exists())

    def test_an_identity_built_on_other_layers_is_refused(self):
        tree = self.build / "tree"
        self.create(tree, upto="0")      # identity t is built on the whole series
        with self.assertRaises(SystemExit) as stop:
            KT.cmd_build(self.build_args(tree, self.build / "out"))
        self.assertIn("create one with --upto", str(stop.exception))
        spec = json.loads((self.repo / "kernel/identities/t.json").read_text())
        (self.repo / "kernel/identities/t.json").write_text(json.dumps(dict(spec, upto="01-a")))
        tree2 = self.build / "tree2"
        self.create(tree2)               # the whole series, which ends at 01-a: the same layers
        (tree2 / ".config").write_text("CONFIG_X=y\n")
        with mock.patch.object(KT.subprocess, "run", side_effect=self.fake_run(compile_rc=1)):
            with self.assertRaises(SystemExit):
                KT.cmd_build(self.build_args(tree2, self.build / "out2"))
        self.assertEqual(json.loads((self.build / "out2/RESULT.json").read_text())["stage"], "compile")

    def test_a_tree_whose_inputs_moved_is_refused(self):
        tree = self.build / "tree"
        self.create(tree)
        (self.repo / "kernel/layers/01-a.patch").write_bytes(b"")
        with self.assertRaises(SystemExit) as stop:
            KT.cmd_build(self.build_args(tree, self.build / "out"))
        self.assertIn("inputs changed since this tree was created", str(stop.exception))

    def test_a_tree_is_fresh_until_built(self):
        tree = self.build / "tree"
        self.create(tree)
        self.assertTrue(KT.fresh(tree))
        (tree / "vmlinux").write_text("")
        self.assertFalse(KT.fresh(tree))

    def ident(self, **kw):
        spec = json.loads((self.repo / "kernel/identities/t.json").read_text())
        spec.update(kw)
        (self.repo / "kernel/identities/t.json").write_text(json.dumps({k: v for k, v in spec.items() if v is not None}))

    def test_an_identity_unsupported_on_the_pin_is_refused_with_its_reason(self):
        tree = self.build / "tree"
        self.create(tree)
        self.ident(expect=None, unsupported="does not link on this pin")
        with self.assertRaises(SystemExit) as stop:
            KT.cmd_build(self.build_args(tree, self.build / "out", no_expect=True))
        self.assertIn("does not link on this pin", str(stop.exception))

    def test_an_identity_with_no_expected_hash_is_refused_unless_asked_and_then_only_on_a_fresh_tree(self):
        tree = self.build / "tree"
        self.create(tree)
        self.ident(expect=None)
        with self.assertRaises(SystemExit) as stop:
            KT.cmd_build(self.build_args(tree, self.build / "out1"))
        self.assertIn("has no expected hash", str(stop.exception))
        with mock.patch.object(KT.subprocess, "run", side_effect=self.fake_run(compile_rc=1)):
            with self.assertRaises(SystemExit):
                KT.cmd_build(self.build_args(tree, self.build / "out2", no_expect=True))
        result = json.loads((self.build / "out2/RESULT.json").read_text())
        self.assertEqual((result["stage"], result["tree_fresh"]), ("compile", True))
        # the run above left a .config: the tree is built now, and a first measurement from it is refused
        with self.assertRaises(SystemExit) as stop:
            KT.cmd_build(self.build_args(tree, self.build / "out3", no_expect=True))
        self.assertIn("was built before", str(stop.exception))

    def test_a_built_tree_with_an_expected_hash_is_recorded_as_not_fresh(self):
        tree = self.build / "tree"
        self.create(tree)
        (tree / ".config").write_text("CONFIG_X=y\n")
        with mock.patch.object(KT.subprocess, "run", side_effect=self.fake_run(compile_rc=1)):
            with self.assertRaises(SystemExit):
                KT.cmd_build(self.build_args(tree, self.build / "out"))
        self.assertIs(json.loads((self.build / "out/RESULT.json").read_text())["tree_fresh"], False)

    def test_an_identity_config_that_leaves_the_repository_is_refused(self):
        tree = self.build / "tree"
        self.create(tree)
        for rel in ("../outside.config", "/etc/passwd", "kernel/../../x"):
            self.ident(config=rel)
            out = self.build / f"out-{abs(hash(rel))}"
            with mock.patch.object(KT.subprocess, "run", side_effect=self.fake_run(compile_rc=1)):
                with self.assertRaises(SystemExit) as stop:
                    KT.cmd_build(self.build_args(tree, out))
            self.assertIn("not a plain relative path", str(stop.exception), rel)

    def test_a_pinned_identity_s_config_is_read_from_its_commit(self):
        run = lambda *a: subprocess.run(["git", "-C", str(self.repo), *a], check=True, capture_output=True).stdout
        run("init", "-q")
        run("config", "user.email", "t@example.invalid")
        run("config", "user.name", "t")
        run("add", "-A")
        run("commit", "-q", "-m", "a")
        commit = run("rev-parse", "HEAD").decode().strip()
        (self.repo / "kernel/identities/t.config").write_text("CONFIG_EDITED=y\n")   # the working tree moves on
        self.ident(tree_commit=commit)
        tree = self.build / "tree"
        KT.cmd_create(type("A", (), {"dest": str(tree), "commit": commit, "upto": None})())
        with mock.patch.object(KT.subprocess, "run", side_effect=self.fake_run(compile_rc=1)):
            with self.assertRaises(SystemExit):
                KT.cmd_build(self.build_args(tree, self.build / "out"))
        self.assertEqual((tree / ".config").read_text(), "CONFIG_X=y\n")
        self.assertEqual(json.loads((self.build / "out/RESULT.json").read_text())["stage"], "compile")

    def test_a_path_that_holds_the_repository_is_refused(self):
        for path in (self.repo, self.repo.parent):
            with self.assertRaises(SystemExit):
                KT.outside_repo(path, "tree")
        KT.outside_repo(self.build / "x", "tree")


class Repository(unittest.TestCase):
    def test_one_pin_and_every_identity_has_its_config(self):
        self.assertTrue(KT.pin_rel().startswith("kernel/tree/linux-"))
        for ident in sorted(KT.IDENT.glob("*.json")):
            spec = json.loads(ident.read_text())
            self.assertTrue((KT.REPO / spec["config"]).is_file(), ident.name)
            if spec.get("unsupported"):     # does not build on the pin: no hash to expect, and a reason
                self.assertFalse(spec["expect"].get("image_sha256"), ident.name)
            else:
                self.assertIn("image_sha256", spec["expect"], ident.name)
            KT.safe_rel(spec["config"], "identity config")
            KT.series_names(KT.RepoView(), spec.get("upto"))      # names a layer of the series, or 0


if __name__ == "__main__":
    unittest.main()
