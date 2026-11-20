#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""The kernel delta as an ordered series of layers.

kernel/layers/series.json names the layers in order. Each layer is a patch to upstream files,
kernel/layers/<name>.patch, plus the owned files (kernel/tree/owned-files.json destinations) it installs whole. An
owned file that several layers write is listed in series.json's "split" instead: the patches carry it, each layer
adding its lines, and the series must end at the repo's copy, which is what `kernel-tree.py sync` installs.
`kernel-tree.py create` applies the series and installs the owned files; this tool checks the series, makes prefix
trees and folds changes into a layer.

Commands:
  verify [--pristine DIR]         every layer applies in order, every owned file is in exactly one layer or split,
                                  every split file ends at the repo's copy, nothing carries the install manifest
  create DEST --upto LAYER        the archive, the layers up to LAYER and their owned files: a prefix tree, for
                                  building one layer's prefix (DEST must not exist)
  fold TREE LAYER [--pristine DIR]
                                  a change made in TREE's upstream files, or in a split file's repo copy, put into
                                  LAYER: applied at LAYER, every later layer replayed on top of it, the patches
                                  rewritten. A later layer that no longer applies stops it, and nothing is written.
  rebase NEW WORK [--pristine DIR]
                                  the series moved onto NEW (an extracted kernel.org release): each layer replayed
                                  in order as a git 3-way cherry-pick in WORK, a git repository of only the files
                                  the series touches (WORK must not exist). A conflict stops it: resolve the files
                                  in WORK, then run `rebase --continue WORK`. When every layer is on NEW, the
                                  patches are rewritten (docs/kernel.md).

The pristine archive is extracted to a temp dir unless --pristine names an extracted copy.
"""
import argparse
import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

TOOLS = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("kernel_tree", TOOLS / "kernel-tree.py")
KT = importlib.util.module_from_spec(spec)
spec.loader.exec_module(KT)

REPO = KT.REPO
LAYERS = REPO / "kernel" / "layers"
SERIES = LAYERS / "series.json"
# install_owned writes the manifest of what it installed; it is never a change to carry
NOT_CARRIED = {".p2nux-owned"}


def load_series(path=SERIES):
    series = json.loads(Path(path).read_text())
    names = [layer["name"] for layer in series["layers"]]
    if len(set(names)) != len(names):
        raise SystemExit(f"{path}: a layer named twice")
    return series


def touched(patch):
    """The files a git diff changes, in order."""
    out = []
    for line in patch.decode().splitlines():
        if line.startswith("diff --git a/"):
            out.append(line.split(" b/", 1)[0][len("diff --git a/"):])
    return out


def apply(patch, cwd, exclude=()):
    args = ["git", "apply", "--whitespace=nowarn", "-p1", *[f"--exclude={e}" for e in exclude], "-"]
    run = subprocess.run(args, cwd=cwd, input=patch, capture_output=True)
    if run.returncode:
        raise SystemExit(f"patch did not apply in {cwd}: {run.stderr.decode().strip()}")


def owned_check(series, owned_rows):
    """Problems: an owned file in no layer or in two, or a layer naming a file the manifest doesn't have."""
    problems, seen = [], {}
    dests = {row["destination"] for row in owned_rows}
    for layer in [*series["layers"], {"name": "split", "owned": series.get("split", [])}]:
        for dest in layer.get("owned", []):
            if dest in seen:
                problems.append(f"{dest}: in {seen[dest]} and {layer['name']}")
            seen[dest] = layer["name"]
            if dest not in dests:
                problems.append(f"{dest}: in {layer['name']} but not in owned-files.json")
    problems += [f"{dest}: in no layer" for dest in sorted(dests - set(seen))]
    return problems


def copy_subset(pristine, files, root):
    for rel in files:
        src = Path(pristine) / rel
        if src.exists():
            (Path(root) / rel).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(src, Path(root) / rel)


def created(patch):
    """The files a git diff creates."""
    return re.findall(r"^diff --git a/(\S+) b/\S+\nnew file mode", patch.decode(), re.M)


def verify(pristine, layer_patches, series, owned_rows, split_final):
    """(problems, report): the series applied in order to copies of the files it touches. split_final maps each split
    owned file to the repo's copy. A file a layer creates must be owned (fold reads only upstream's files and the
    owned repo copies)."""
    files = sorted({f for p in layer_patches for f in touched(p)} - NOT_CARRIED)
    problems = owned_check(series, owned_rows)
    owned = {row["destination"] for row in owned_rows}
    for layer, patch in zip(series["layers"], layer_patches):
        problems += [f"{layer['name']}: creates {rel}, which is not an owned file"
                     for rel in created(patch) if rel not in owned and rel not in NOT_CARRIED]
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        copy_subset(pristine, files, root)
        for layer, patch in zip(series["layers"], layer_patches):
            if NOT_CARRIED & set(touched(patch)):
                problems.append(f"{layer['name']}: carries {sorted(NOT_CARRIED)}")
            if patch.strip():
                run = subprocess.run(["git", "apply", "--whitespace=nowarn", "-p1",
                                      *[f"--exclude={e}" for e in NOT_CARRIED], "-"],
                                     cwd=root, input=patch, capture_output=True)
                if run.returncode:
                    problems.append(f"{layer['name']}: does not apply: {run.stderr.decode().strip()[:300]}")
                    break
        for dest, data in sorted(split_final.items()):
            got = root / dest
            if not got.exists() or got.read_bytes() != data:
                problems.append(f"{dest}: the series does not end at the repo's copy")
    return problems, {"files": len(files), "layers": len(layer_patches)}


def layer_patches(series):
    return [(LAYERS / f"{layer['name']}.patch").read_bytes() for layer in series["layers"]]


def split_finals(series, owned_rows):
    source = {row["destination"]: row["source"] for row in owned_rows}
    return {dest: KT.lf(KT.RepoView().read(source[dest])) for dest in series.get("split", []) if dest in source}


def pristine_dir(arg, tmp):
    if arg:
        if not Path(arg).is_dir():
            raise SystemExit(f"--pristine {arg}: no such directory (an extracted kernel.org release)")
        return Path(arg)
    pin = KT.load(REPO / KT.pin_rel(KT.RepoView()))
    archive = KT.checked_archive(pin)
    out = Path(tmp) / "pristine"
    out.mkdir()
    KT.extract_archive(archive, out)
    return out


def cmd_verify(args):
    series = load_series()
    owned = KT.load(KT.OWNED)["files"]
    with tempfile.TemporaryDirectory() as tmp:
        problems, report = verify(pristine_dir(args.pristine, tmp), layer_patches(series), series, owned,
                                  split_finals(series, owned))
    for p in problems:
        print("  ", p)
    verdict = "FAIL" if problems else "PASS"
    print(f"{verdict}: {report['layers']} layers applied in order, {report['files']} files carried, {len(owned)} owned "
          f"files ({len(series.get('split', []))} split by line), {len(problems)} problems")
    return 1 if problems else 0


def cmd_create(args):
    view = KT.RepoView()
    dest, _pin, parts, changed = KT.make_tree(args.dest, view, upto=args.upto)
    print(f"created {dest}: layers through {args.upto} ({len(parts)}), {len(changed)} owned files")
    return 0


# --- fold --------------------------------------------------------------------------------------------------

def added_upstream(pristine, tree, owned_dests, skip):
    """Files in TREE that PRISTINE lacks, that no owned row installs and that Linux's .gitignore files do not name: a
    new source file. fold reads only the archive's files and the owned ones, so it would drop such a file without a
    word; the caller refuses it instead. Linux ignores every file a build writes, so a built tree adds nothing here."""
    with tempfile.TemporaryDirectory() as tmp:
        env = dict(os.environ, GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1")   # the tree's ignores alone
        subprocess.run(["git", "init", "-q", tmp], check=True, env=env)
        run = subprocess.run(["git", f"--git-dir={tmp}/.git", f"--work-tree={tree}", "ls-files", "-z", "--others",
                              "--exclude-standard"], check=True, env=env, capture_output=True)
    rels = [r for r in run.stdout.decode(errors="surrogateescape").split("\0") if r]
    return sorted(r for r in rels if r not in owned_dests and r.split("/")[0] not in KT.RESERVED
                  and not KT.excluded(r, skip) and not (Path(pristine) / r).exists()
                  and not (Path(pristine) / r).is_symlink())


def changed_upstream(pristine, tree, owned_dests, skip):
    """Upstream files whose content or mode in TREE differs from PRISTINE: the archive's files only, so a built
    tree's outputs are never taken for changes. A new non-owned file is not supported: make it owned."""
    out = []
    for rel, p in sorted(KT.walk(pristine).items()):
        if rel in owned_dests or KT.excluded(rel, skip):
            continue
        q = Path(tree) / rel
        if not q.exists() and not q.is_symlink():
            raise SystemExit(f"{tree} lacks the upstream file {rel}: the series never removes one")
        if p.is_symlink() or q.is_symlink():
            if not (p.is_symlink() and q.is_symlink() and os.readlink(p) == os.readlink(q)):
                out.append(rel)
            continue
        ps, qs = p.stat(), q.stat()
        if ps.st_size != qs.st_size or (ps.st_mode & 0o777) != (qs.st_mode & 0o777) or p.read_bytes() != q.read_bytes():
            out.append(rel)
    return out


def git(work, *a, check=True, data=None):
    run = subprocess.run(["git", "-C", str(work), *a], input=data, capture_output=True)
    if check and run.returncode:
        raise SystemExit(f"git {' '.join(a)}: {run.stderr.decode().strip()[:400]}")
    return run


def history(work, pristine, files, names, patches):
    """WORK made a git repository: pristine's copy of files, then one commit per layer, each named for it, on branch
    `series`. Returns the layers' commits."""
    work = Path(work)
    work.mkdir(parents=True, exist_ok=True)
    git(work, "init", "-q")
    git(work, "symbolic-ref", "HEAD", "refs/heads/series")
    for k, v in (("user.email", "layers@p2nux"), ("user.name", "kernel-layers"), ("core.autocrlf", "false")):
        git(work, "config", k, v)
    copy_subset(pristine, files, work)
    git(work, "add", "-A")
    git(work, "commit", "-q", "--allow-empty", "-m", "pristine")
    commits = []
    for name, patch in zip(names, patches):
        if patch.strip():
            git(work, "apply", "--whitespace=nowarn", "-p1", "-", data=patch)
        git(work, "add", "-A")
        git(work, "commit", "-q", "--allow-empty", "-m", name)
        commits.append(git(work, "rev-parse", "HEAD").stdout.decode().strip())
    return commits


def export(work, count):
    """The patches of the last `count` commits on WORK's HEAD, oldest first."""
    heads = git(work, "rev-list", "--reverse", "HEAD").stdout.decode().split()
    if len(heads) != count + 1:
        raise SystemExit(f"{work}: want a base and {count} layer commits on HEAD, found {len(heads)} commits")
    return [git(work, "diff", "--binary", "--no-renames", "--full-index", a, b).stdout
            for a, b in zip(heads, heads[1:])]


def belongs(work, change, names, commits):
    """The later layer a change that did not apply belongs in: the first one it applies on. The change is made
    against the series' end, so the last layer takes it at the latest."""
    for name, commit in zip(names, commits):
        git(work, "checkout", "-q", "--detach", commit)
        if not git(work, "apply", "--check", "--whitespace=nowarn", "-p1", "-", data=change, check=False).returncode:
            return name
    return names[-1]


def fold(pristine, wanted_files, series, patches, layer_name, work):
    """The series with a change folded into layer_name: [patch bytes per layer], or SystemExit. wanted_files maps
    every path whose final content should change to that content (a tree's upstream files, the split files'
    repo copies); a path not named keeps the series' result."""
    names = [layer["name"] for layer in series["layers"]]
    if layer_name not in names:
        raise SystemExit(f"no layer {layer_name}; the layers are {', '.join(names)}")
    at = names.index(layer_name)
    files = sorted(({f for p in patches for f in touched(p)} | set(wanted_files)) - NOT_CARRIED)
    work = Path(work)
    commits = history(work, pristine, files, names, patches)
    for rel, data in wanted_files.items():
        (work / rel).parent.mkdir(parents=True, exist_ok=True)
        (work / rel).write_bytes(data)
    git(work, "add", "-A")
    change = git(work, "diff", "--cached", "--binary", "--full-index").stdout
    if not change.strip():
        raise SystemExit("nothing to fold: the tree and the split files are the series' result")
    git(work, "commit", "-q", "-m", "wanted")
    wanted = git(work, "rev-parse", "HEAD").stdout.decode().strip()
    git(work, "checkout", "-q", "-b", "fold", commits[at])
    run = git(work, "apply", "--whitespace=nowarn", "-p1", "-", data=change, check=False)
    if run.returncode:
        raise SystemExit(f"the change does not apply at {layer_name}: it touches what a later layer writes; "
                         f"fold it into {belongs(work, change, names[at + 1:], commits[at + 1:])}:"
                         f"\n{run.stderr.decode().strip()[:600]}")
    git(work, "add", "-A")
    git(work, "commit", "-q", "--allow-empty", "--amend", "--no-edit")
    for name, commit in zip(names[at + 1:], commits[at + 1:]):
        run = git(work, "cherry-pick", "--allow-empty", "--keep-redundant-commits", commit, check=False)
        if run.returncode:
            raise SystemExit(f"{name} no longer applies on top of the change folded into {layer_name}:\n"
                             f"{(run.stdout + run.stderr).decode().strip()[:600]}")
    if git(work, "diff", "--name-only", wanted, "HEAD").stdout.strip():
        raise SystemExit("the folded series does not end at the wanted tree")
    return export(work, len(names))


# --- rebase ------------------------------------------------------------------------------------------------

def rebase_start(old_pristine, new_pristine, series, patches, work):
    """WORK set up: the series on old_pristine (branch `series`), and branch `rebase` holding new_pristine's copy of
    the same files, onto which rebase_continue replays the layers."""
    work = KT.outside_repo(work, "rebase work directory")
    if work.exists():
        raise SystemExit(f"refusing: {work} exists (to resume, use rebase --continue)")
    names = [layer["name"] for layer in series["layers"]]
    files = sorted({f for p in patches for f in touched(p)} - NOT_CARRIED)
    history(work, old_pristine, files, names, patches)
    git(work, "checkout", "-q", "--orphan", "rebase")
    git(work, "rm", "-rq", "--cached", ".")
    for rel in files:
        q = work / rel
        if q.exists() or q.is_symlink():
            q.unlink()
    copy_subset(new_pristine, files, work)
    git(work, "add", "-A")
    git(work, "commit", "-q", "--allow-empty", "-m", "upstream")


def rebase_continue(work, series):
    """Replay the layers not yet on branch `rebase`. (True, patches) when every layer is on, (False, message) at a
    conflict, left in WORK for resolving."""
    work = Path(work)
    names = [layer["name"] for layer in series["layers"]]
    if (work / ".git" / "CHERRY_PICK_HEAD").exists():
        git(work, "add", "-A")
        markers = [line for line in git(work, "diff", "--cached", "--check", check=False).stdout.decode().splitlines()
                   if "leftover conflict marker" in line]
        if markers:
            return False, "conflict markers left:\n  " + "\n  ".join(markers[:20])
        git(work, "commit", "-q", "--allow-empty", "--no-edit")
    done = git(work, "log", "--format=%s", "series..HEAD", check=False).stdout.decode().split("\n")[::-1]
    done = [d for d in done if d and d != "upstream"]
    if done != names[:len(done)]:
        raise SystemExit(f"{work}: branch rebase holds {done}, not a prefix of the series")
    old = dict(line.split(" ", 1)[::-1] for line in
               git(work, "log", "--format=%H %s", "series").stdout.decode().splitlines())
    for name in names[len(done):]:
        run = git(work, "cherry-pick", "--allow-empty", "--keep-redundant-commits", old[name], check=False)
        if run.returncode:
            conflicted = git(work, "diff", "--name-only", "--diff-filter=U").stdout.decode().split()
            return False, (f"{name} conflicts on the new release in: {', '.join(conflicted) or '(see git status)'}\n"
                           f"resolve them in {work} (each file holds git's conflict markers), then run "
                           f"tools/kernel-layers.py rebase --continue {work}")
    return True, export(work, len(names))


def fold_source(tree):
    """The tree a fold reads must be what create makes from the repository now: the whole series, from the working
    tree's inputs. fold takes the tree as the series' wanted end, so a tree of fewer layers, or one made before the
    layers last changed, would fold the difference back out of them: a prefix's tree would empty the later layers."""
    view, made = KT.tree_inputs(Path(tree))
    if made.get("repo_inputs") != "working-tree":
        raise SystemExit(f"refusing: {tree} was created from commit {made.get('repo_inputs')}; fold writes the "
                         f"working tree's layers, so create the tree from the working tree")
    if made.get("upto") is not None:
        raise SystemExit(f"refusing: {tree} holds the layers through {made['upto']}, not the whole series; fold "
                         f"would take the later layers' changes out of them. Create a tree of the whole series")
    view = KT.RepoView()
    now = KT.inputs_record(view, view.json(KT.pin_rel(view)), KT.delta(view), None)
    moved = [k for k in ("archive_sha256", "delta_sha256", "owned_manifest_sha256") if made.get(k) != now[k]]
    if moved:
        raise SystemExit(f"refusing: the repository's inputs changed since {tree} was created ({', '.join(moved)}); "
                         f"a fold from it would undo the change. Create a new tree")


def refresh_records(tree, owned, upstream):
    """After a fold the tree is what create makes from the new series (fold checked that the series ends at it), so
    its records are written again: build then takes it, and a second fold from it is checked against the new layers.
    The manifest holds UPSTREAM's files only, the archive's (a layer creates no file but an owned one), as create's
    does: a tree built before the fold holds a build's outputs too, which are not upstream files."""
    tree = Path(tree)
    view = KT.RepoView()
    skip = owned.get("exclude_from_tree", [])
    dests = {row["destination"] for row in owned["files"]}
    hashes = {}
    for rel in sorted(upstream):
        if rel in KT.RESERVED or rel in dests or KT.excluded(rel, skip):
            continue
        q = tree / rel
        hashes[rel] = "link:" + os.readlink(q) if q.is_symlink() else KT.file_sha(q)
    manifest = (json.dumps(hashes, indent=0, sort_keys=True) + "\n").encode()
    KT.record(tree, KT.MANIFEST).write_bytes(manifest)
    made = dict(KT.inputs_record(view, view.json(KT.pin_rel(view)), KT.delta(view), None),
                manifest_sha256=KT.sha256(manifest), files=len(hashes))
    KT.record(tree, KT.MARKER).write_text(json.dumps(made, indent=1) + "\n")


def cmd_fold(args):
    fold_source(args.tree)
    series = load_series()
    owned = KT.load(KT.OWNED)
    patches = layer_patches(series)
    owned_dests = {row["destination"] for row in owned["files"]}
    with tempfile.TemporaryDirectory() as tmp:
        pristine = pristine_dir(args.pristine, tmp)
        changed = changed_upstream(pristine, args.tree, owned_dests, owned["exclude_from_tree"])
        added = added_upstream(pristine, args.tree, owned_dests, owned["exclude_from_tree"])
        if added:
            raise SystemExit(f"{args.tree} holds files neither upstream's nor owned ({len(added)}), e.g. {added[:5]}: "
                             f"fold carries neither a new file nor its removal. Make a new file owned "
                             f"(owned-files.json and its layer), or remove it")
        # a layer is a patch of file contents: a mode or symlink change would be lost in the fold, so it is refused
        for rel in changed:
            p, q = pristine / rel, Path(args.tree) / rel
            if p.is_symlink() or q.is_symlink() or (p.exists() and (p.stat().st_mode & 0o777) != (q.stat().st_mode & 0o777)):
                raise SystemExit(f"{rel}: a mode or symlink change; fold carries file contents only")
        wanted = {rel: (Path(args.tree) / rel).read_bytes() for rel in changed}
        # a file the series changes that the tree has back at pristine: the change is its return to pristine
        carried = {f for p in patches for f in touched(p)} - NOT_CARRIED - owned_dests - set(changed)
        wanted.update({rel: (pristine / rel).read_bytes() for rel in carried if (pristine / rel).exists()})
        wanted.update(split_finals(series, owned["files"]))
        new = fold(pristine, wanted, series, patches, args.layer, Path(tmp) / "work")
        upstream = set(KT.walk(pristine))
    rewritten = []
    for layer, old, data in zip(series["layers"], patches, new):
        if data != old:
            (LAYERS / f"{layer['name']}.patch").write_bytes(data)
            rewritten.append(layer["name"])
    refresh_records(args.tree, owned, upstream)
    print(f"folded into {args.layer}: rewrote {', '.join(rewritten) or 'nothing'}; {args.tree}'s records follow")
    return 0


def cmd_rebase(args):
    series = load_series()
    if args.cont:
        work = Path(args.new)
    else:
        if not args.work:
            raise SystemExit("rebase NEW WORK, or rebase --continue WORK")
        work = Path(args.work)
        with tempfile.TemporaryDirectory() as tmp:
            rebase_start(pristine_dir(args.pristine, tmp), Path(args.new), series, layer_patches(series), work)
    ok, out = rebase_continue(work, series)
    if not ok:
        print(out)
        return 1
    rewritten = []
    for layer, old, data in zip(series["layers"], layer_patches(series), out):
        if data != old:
            (LAYERS / f"{layer['name']}.patch").write_bytes(data)
            rewritten.append(layer["name"])
    print(f"every layer is on the new release; rewrote {', '.join(rewritten) or 'nothing'}. Next: move the pin to the "
          f"new release, then verify --pristine NEW")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("verify")
    p.add_argument("--pristine")
    p.set_defaults(fn=cmd_verify)
    p = sub.add_parser("create")
    p.add_argument("dest")
    p.add_argument("--upto", required=True)
    p.set_defaults(fn=cmd_create)
    p = sub.add_parser("fold")
    p.add_argument("tree")
    p.add_argument("layer")
    p.add_argument("--pristine")
    p.set_defaults(fn=cmd_fold)
    p = sub.add_parser("rebase")
    p.add_argument("new", help="the extracted new release; with --continue, WORK")
    p.add_argument("work", nargs="?")
    p.add_argument("--continue", dest="cont", action="store_true")
    p.add_argument("--pristine")
    p.set_defaults(fn=cmd_rebase)
    args = ap.parse_args()
    return args.fn(args)


if __name__ == "__main__":
    sys.exit(main())
