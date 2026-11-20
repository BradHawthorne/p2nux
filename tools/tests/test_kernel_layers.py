# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""tools/kernel-layers.py: the series checked on its own, owned files one layer each, and changes folded into a layer."""
import importlib.util
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
spec = importlib.util.spec_from_file_location("kernel_layers", TOOLS / "kernel-layers.py")
L = importlib.util.module_from_spec(spec)
spec.loader.exec_module(L)

BASE = "one\ntwo\nthree\nfour\nfive\nsix\nseven\neight\nnine\nten\neleven\ntwelve\n"


def diff(before, after, name="a.c"):
    """A git diff of one file, from before (None: the file is new) to after."""
    with tempfile.TemporaryDirectory() as tmp:
        g = Path(tmp)
        run = lambda *a: subprocess.run(["git", "-C", tmp, *a], check=True, capture_output=True).stdout
        run("init", "-q")
        run("config", "user.email", "t@t")
        run("config", "user.name", "t")
        if before is not None:
            (g / name).write_text(before)
        run("add", "-A")
        run("commit", "-q", "--allow-empty", "-m", "a")
        (g / name).write_text(after)
        run("add", "-A")
        return run("diff", "--cached", "--full-index")


def applied(pristine, patches, name="a.c"):
    """The file's content after the patches, applied in order to a copy of pristine."""
    with tempfile.TemporaryDirectory() as tmp:
        L.copy_subset(pristine, [name], tmp)
        for p in patches:
            if p.strip():
                L.apply(p, tmp)
        return (Path(tmp) / name).read_text()


class Layers(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.pristine = Path(self.tmp.name) / "pristine"
        self.pristine.mkdir()
        (self.pristine / "a.c").write_text(BASE)
        self.mid = BASE.replace("two\n", "TWO\n")
        self.final = self.mid.replace("eleven\n", "ELEVEN\n")
        self.patches = [diff(BASE, self.mid), diff(self.mid, self.final)]
        self.series = {"layers": [{"name": "01-x", "owned": ["o1"]}, {"name": "02-y", "owned": ["o2"]}]}
        self.owned = [{"destination": "o1"}, {"destination": "o2"}]

    def tearDown(self):
        self.tmp.cleanup()

    def test_a_series_that_applies_passes(self):
        problems, report = L.verify(self.pristine, self.patches, self.series, self.owned, {})
        self.assertEqual(problems, [])
        self.assertEqual(report["files"], 1)

    def test_a_layer_that_does_not_apply_fails(self):
        problems, _ = L.verify(self.pristine, [diff(BASE, self.mid), diff(BASE, self.final)], self.series,
                               self.owned, {})
        self.assertEqual(len(problems), 1)
        self.assertTrue(problems[0].startswith("02-y: does not apply"), problems)

    def test_owned_files_belong_to_one_layer(self):
        series = {"layers": [{"name": "01-x", "owned": ["o1", "o9"]}, {"name": "02-y", "owned": ["o1"]}]}
        self.assertEqual(L.owned_check(series, self.owned),
                         ["o9: in 01-x but not in owned-files.json", "o1: in 01-x and 02-y", "o2: in no layer"])

    def test_a_split_owned_file_must_end_at_the_repo_copy(self):
        series = {"layers": [{"name": "01-x", "owned": ["o1"]}, {"name": "02-y", "owned": []}], "split": ["o2"]}
        grown = [self.patches[0] + diff(None, "x\n", name="o2"), self.patches[1] + diff("x\n", "x\ny\n", name="o2")]
        self.assertEqual(L.verify(self.pristine, grown, series, self.owned, {"o2": b"x\ny\n"})[0], [])
        short = [self.patches[0] + diff(None, "x\n", name="o2"), self.patches[1]]
        self.assertEqual(L.verify(self.pristine, short, series, self.owned, {"o2": b"x\ny\n"})[0],
                         ["o2: the series does not end at the repo's copy"])

    def test_a_layer_may_create_only_owned_files(self):
        grown = [self.patches[0], self.patches[1] + diff(None, "x\n", name="new.c")]
        self.assertIn("02-y: creates new.c, which is not an owned file",
                      L.verify(self.pristine, grown, self.series, self.owned, {})[0])

    def test_the_install_manifest_is_never_carried(self):
        carried = diff(None, "o1\n", name=".p2nux-owned")
        problems, _ = L.verify(self.pristine, [self.patches[0], self.patches[1] + carried], self.series, self.owned,
                               {})
        self.assertIn("02-y: carries ['.p2nux-owned']", problems)

    def test_a_change_folded_into_the_first_layer_replays_the_second(self):
        wanted = self.final.replace("six\n", "SIX\n")
        with tempfile.TemporaryDirectory() as work:
            new = L.fold(self.pristine, {"a.c": wanted.encode()}, self.series, self.patches, "01-x", work)
        self.assertEqual(applied(self.pristine, new[:1]), self.mid.replace("six\n", "SIX\n"))
        self.assertEqual(applied(self.pristine, new), wanted)
        self.assertEqual(new[1].count(b"\n+"), self.patches[1].count(b"\n+"))

    def test_a_change_to_what_a_later_layer_writes_is_refused_there(self):
        wanted = self.final.replace("ELEVEN\n", "ELEVEN!\n")
        with tempfile.TemporaryDirectory() as work:
            with self.assertRaises(SystemExit) as stop:
                L.fold(self.pristine, {"a.c": wanted.encode()}, self.series, self.patches, "01-x", work)
        self.assertIn("does not apply at 01-x", str(stop.exception))
        self.assertIn("fold it into 02-y", str(stop.exception))     # the layer it belongs in, named
        with tempfile.TemporaryDirectory() as work:
            new = L.fold(self.pristine, {"a.c": wanted.encode()}, self.series, self.patches, "02-y", work)
        self.assertEqual(new[0], self.patches[0])
        self.assertEqual(applied(self.pristine, new), wanted)

    def test_the_refusal_names_the_first_later_layer_that_takes_the_change(self):
        series = {"layers": [*self.series["layers"], {"name": "03-z", "owned": []}]}
        patches = [*self.patches, diff(self.final, self.final.replace("six\n", "SIX\n"))]
        wanted = self.final.replace("six\n", "SIX\n").replace("ELEVEN\n", "ELEVEN!\n")
        with tempfile.TemporaryDirectory() as work:
            with self.assertRaises(SystemExit) as stop:
                L.fold(self.pristine, {"a.c": wanted.encode()}, series, patches, "01-x", work)
        self.assertIn("fold it into 02-y", str(stop.exception))

    def test_a_new_file_neither_upstream_nor_owned_is_found_and_ignored_outputs_are_not(self):
        tree = Path(self.tmp.name) / "tree"
        L.copy_subset(self.pristine, ["a.c"], tree)
        for rel in ("new.c", "drivers/o1", "built.o", ".p2nux-tree", "a.c.orig"):
            (tree / rel).parent.mkdir(parents=True, exist_ok=True)
            (tree / rel).write_text("x\n")
        (self.pristine / ".gitignore").write_text("*.o\n")
        (tree / ".gitignore").write_text("*.o\n")
        self.assertEqual(L.added_upstream(self.pristine, tree, {"drivers/o1"}, ["*.orig"]), ["new.c"])

    def test_folding_no_change_is_refused(self):
        with tempfile.TemporaryDirectory() as work:
            with self.assertRaises(SystemExit) as stop:
                L.fold(self.pristine, {"a.c": self.final.encode()}, self.series, self.patches, "01-x", work)
        self.assertIn("nothing to fold", str(stop.exception))

    def new_release(self, text):
        new = Path(self.tmp.name) / "new"
        new.mkdir()
        (new / "a.c").write_text(text)
        return new

    def test_a_rebase_carries_each_layer_onto_upstream_drift(self):
        new = self.new_release("zero\n" + BASE.replace("six\n", "six upstream\n"))
        work = Path(self.tmp.name) / "work"
        L.rebase_start(self.pristine, new, self.series, self.patches, work)
        ok, out = L.rebase_continue(work, self.series)
        self.assertTrue(ok, out)
        self.assertEqual(applied(new, out[:1]), "zero\n" + self.mid.replace("six\n", "six upstream\n"))
        self.assertEqual(applied(new, out), "zero\n" + self.final.replace("six\n", "six upstream\n"))

    def test_a_rebase_stops_at_a_conflict_and_continues_once_resolved(self):
        new = self.new_release(BASE.replace("eleven\n", "eleven upstream\n"))
        work = Path(self.tmp.name) / "work"
        L.rebase_start(self.pristine, new, self.series, self.patches, work)
        ok, out = L.rebase_continue(work, self.series)
        self.assertFalse(ok)
        self.assertIn("02-y conflicts on the new release in: a.c", out)
        self.assertFalse(L.rebase_continue(work, self.series)[0])   # the markers are still there
        resolved = self.mid.replace("eleven\n", "ELEVEN upstream\n")
        (work / "a.c").write_text(resolved)
        ok, out = L.rebase_continue(work, self.series)
        self.assertTrue(ok, out)
        self.assertEqual(applied(new, out), resolved)
        self.assertEqual(applied(new, out[:1]), self.mid.replace("eleven\n", "eleven upstream\n"))

    def test_a_fold_s_refreshed_manifest_holds_the_archive_s_files_only(self):
        tree = Path(self.tmp.name) / "tree"
        (tree / "drivers").mkdir(parents=True)
        (tree / "a.c").write_text(self.final)
        (tree / "o1").write_text("owned\n")
        (tree / "vmlinux").write_text("a build output\n")
        (tree / "drivers" / "a.o").write_text("another\n")
        L.refresh_records(tree, {"files": [{"destination": "o1"}]}, {"a.c", "o1"})
        manifest = json.loads((tree / ".p2nux-manifest").read_text())
        self.assertEqual(manifest, {"a.c": L.KT.file_sha(tree / "a.c")})
        self.assertEqual(json.loads((tree / ".p2nux-tree").read_text())["files"], 1)

    def test_the_repo_series_names_each_layer_once_and_has_its_patch(self):
        series = L.load_series()
        for layer in series["layers"]:
            self.assertTrue((L.LAYERS / f"{layer['name']}.patch").is_file(), layer["name"])
            self.assertTrue({"group", "what", "upstream", "owned"} <= set(layer), layer["name"])
        owned = json.loads((L.REPO / "kernel/tree/owned-files.json").read_text())["files"]
        self.assertEqual(L.owned_check(series, owned), [])


class Pristine(unittest.TestCase):
    def test_the_pinned_archive_is_checked_before_it_is_extracted(self):
        from unittest import mock
        import tarfile
        with tempfile.TemporaryDirectory() as tmp:
            archive = Path(tmp) / "wrong.tar"
            with tarfile.open(archive, "w") as tf:
                tf.addfile(tarfile.TarInfo("linux/x"))
            (Path(tmp) / "x").mkdir()
            with mock.patch.object(L.KT, "load", return_value={"archive": str(archive), "sha256": "0" * 64}):
                with self.assertRaises(SystemExit):
                    L.pristine_dir(None, Path(tmp) / "x")
            self.assertEqual(list((Path(tmp) / "x").iterdir()), [])


class PristineDir(unittest.TestCase):
    def test_a_pristine_that_is_not_a_directory_is_refused_as_such(self):
        with tempfile.TemporaryDirectory() as tmp:
            for arg in (Path(tmp) / "nonexistent", Path(__file__)):
                with self.assertRaises(SystemExit) as stop:
                    L.pristine_dir(str(arg), tmp)
                self.assertIn("no such directory", str(stop.exception))


class Toolchain(unittest.TestCase):
    """toolchain/build.sh --paths: the guard that runs before anything is fetched or removed."""

    def paths(self, workspace, *prefix):
        env = dict(__import__("os").environ, P2NUX_BUILD=str(workspace))
        return subprocess.run(["bash", str(L.REPO / "toolchain/build.sh"), "--paths", *map(str, prefix)], env=env,
                              capture_output=True, text=True).returncode

    def test_paths_outside_the_repository_pass(self):
        with tempfile.TemporaryDirectory() as tmp:
            self.assertEqual(self.paths(tmp), 0)
            self.assertEqual(self.paths(tmp, Path(tmp) / "tc"), 0)

    def test_the_repository_its_inside_and_overlaps_are_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            for workspace, prefix in ((L.REPO, ()), (L.REPO / "ws", ()), (tmp, (L.REPO,)), (tmp, (L.REPO.parent,)),
                                      (tmp, ("/",)), (tmp, (tmp,)), (tmp, (Path(tmp) / "toolchain-build",)),
                                      (tmp, (Path(tmp) / "sources/x",)), ("/", ())):
                self.assertEqual(self.paths(workspace, *prefix), 1, (workspace, prefix))

    def test_a_workspace_that_holds_the_repository_is_refused_by_the_tools_too(self):
        import os
        from bench import paths
        saved = os.environ.get("P2NUX_BUILD")
        try:
            for ws in (L.REPO.parent, L.REPO):
                os.environ["P2NUX_BUILD"] = str(ws)
                with self.assertRaises(SystemExit):
                    paths.build_dir()
        finally:
            if saved is None:
                os.environ.pop("P2NUX_BUILD", None)
            else:
                os.environ["P2NUX_BUILD"] = saved


if __name__ == "__main__":
    unittest.main()
