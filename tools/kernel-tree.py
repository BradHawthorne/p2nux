#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""The kernel tree: created from the pinned kernel.org archive and this repository, built as an identity.

The repository is the only source of what changes upstream Linux. The pin is found by shape, so a re-pin renames it:
  kernel/tree/linux-*.pin.json        the pinned kernel.org archive and the cross toolchain
  kernel/layers/series.json           the delta: ordered layers, kernel/layers/<name>.patch (tools/kernel-layers.py)
  kernel/tree/owned-files.json        repository files installed whole into the tree (one owner each, LF)
  kernel/identities/<name>.json       a build: the layers it is built on, its .config, its KBUILD pins, its hashes

Commands:
  create DEST                 extract the archive, apply the layers in order, install the owned files, and record
                              every upstream file's hash (DEST must not exist, nor be inside the repository)
  create DEST --commit C      the same, with the repository's inputs taken from commit C
  create DEST --upto LAYER    the layers through LAYER only (0: none, mainline as released), for an identity built on
                              a prefix of the series (its "upto")
  sync TREE                   reinstall the owned files into TREE; report what changed
  build TREE IDENTITY [--out DIR] [--no-pins] [--toolchain-bin DIR] [--dev-tree] [--no-expect]
                              check the tree against what create recorded, configure, build the Image, and write a new
                              run directory: RESULT.json (also when the build fails), the Image and its evidence. An
                              identity with no expected hash is refused unless --no-expect (a first measurement, which
                              needs a fresh tree: one never built). An identity that names "unsupported" (the
                              reason it does not build on the current pin) is refused with that reason
  symdiff OUT_A OUT_B --allow J
                              B's symbols may differ from A's only where J allows
  ledger OUT [--compare OUT2] bytes per subsystem and class from a build output (build writes ledger.json)
"""
import argparse
import fnmatch
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # tools/, so `python3 -I` finds bench too
from bench import paths  # noqa: E402

REPO = Path(__file__).resolve().parent.parent

TREE_DIR = REPO / "kernel" / "tree"
OWNED = TREE_DIR / "owned-files.json"
OWNED_REL = "kernel/tree/owned-files.json"
SERIES_REL = "kernel/layers/series.json"
IDENT = REPO / "kernel" / "identities"

MARKER = ".p2nux-tree"          # what create made the tree from
INSTALLED = ".p2nux-owned"      # the owned files the last install put in the tree
MANIFEST = ".p2nux-manifest"    # every upstream file's sha256 as create left it
RESERVED = {MARKER, INSTALLED, MANIFEST}
BUILDER = ("tools/kernel-tree.py", "tools/bench/paths.py", "tools/bench/__init__.py")


MAINLINE = "0"   # --upto 0, an identity's "upto": "0": layer 0, the archive as released with no layer applied


def series_names(view, upto=None):
    """The series' layer names in order, through UPTO when given (MAINLINE: none)."""
    names = [layer["name"] for layer in view.json(SERIES_REL)["layers"]]
    if upto is None:
        return names
    if upto == MAINLINE:
        return []
    if upto not in names:
        raise SystemExit(f"no layer {upto}; the layers are {', '.join(names)}")
    return names[: names.index(upto) + 1]


def delta(view=None, upto=None):
    """The delta to upstream for this view, in apply order: [(rel, bytes)], the series' layers (through UPTO)."""
    view = view or RepoView()
    return [(rel, view.read(rel)) for rel in (f"kernel/layers/{n}.patch" for n in series_names(view, upto))]


def delta_sha(parts):
    """One digest for the delta: the series' patches concatenated in order."""
    return sha256(b"".join(data for _rel, data in parts))


def pin_rel(view=None):
    """The one linux-*.pin.json in this view's kernel/tree."""
    view = view or RepoView()
    if view.commit is None:
        names = [p.relative_to(REPO).as_posix() for p in TREE_DIR.iterdir() if p.is_file()]
    else:
        # A trailing slash lists the directory's entries, not the tree object itself.
        listed = subprocess.run(
            ["git", "-C", str(REPO), "ls-tree", "--name-only", view.commit, "kernel/tree/"],
            check=True, capture_output=True).stdout.decode()
        names = [ln.strip() for ln in listed.splitlines() if ln.strip()]
    pins = [n for n in names if Path(n).name.startswith("linux-") and n.endswith(".pin.json")]
    if len(pins) != 1:
        raise SystemExit(f"want exactly one kernel/tree/linux-*.pin.json, found {pins}")
    return pins[0]


def checked_archive(pin):
    """The pinned archive's path, once its sha256 is the pin's. Nothing is extracted before this."""
    archive = paths.expand(pin["archive"])
    if not archive.is_file():
        raise SystemExit(f"no archive at {archive}; fetch it, then check it against the pin:\n"
                         f"  curl -fL -o {archive} {pin.get('url', '<the url pinned in kernel/tree>')}")
    got = file_sha(archive)
    if got != pin["sha256"]:
        raise SystemExit(f"archive {archive}: sha256 {got} != pinned {pin['sha256']}")
    return archive


def extract_archive(archive, dest):
    """Unpack a kernel.org tarball (call checked_archive first). Releases are .tar.xz; an -rc snapshot is .tar.gz."""
    name = Path(archive).name
    if name.endswith((".tar.xz", ".txz")):
        flags = ["-xJf"]
    elif name.endswith((".tar.gz", ".tgz")):
        flags = ["-xzf"]
    elif name.endswith(".tar"):
        flags = ["-xf"]
    else:
        raise SystemExit(f"refusing archive {name}: expected .tar.xz or .tar.gz")
    subprocess.run(["tar", *flags, str(archive), "--strip-components=1", "-C", str(dest)], check=True)


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def file_sha(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def lf(data):
    return data.replace(b"\r\n", b"\n")


def load(path):
    return json.loads(Path(path).read_text(encoding="utf-8"))


def excluded(rel, patterns):
    for pat in patterns:
        if pat.endswith("/") and (rel == pat[:-1] or rel.startswith(pat)):
            return True
        if fnmatch.fnmatch(rel, pat) or fnmatch.fnmatch(os.path.basename(rel), pat):
            return True
    return False


# --- paths: nothing is written, removed or read through a path that leaves its root ---------------------------

def safe_rel(rel, what):
    """REL as a plain relative path: no absolute path, no '.' or '..' part, no .git, not a tree's own record."""
    s = str(rel)
    parts = s.split("/")
    if (not s or s.startswith("/") or "\\" in s or any(p in ("", ".", "..") for p in parts) or ".git" in parts
            or parts[0] in RESERVED):
        raise SystemExit(f"refusing {what} {s!r}: not a plain relative path")
    return s


def contained(root, rel, what):
    """ROOT/REL, refused when it is a symlink or an existing ancestor leads outside ROOT."""
    root = Path(root).resolve()
    path = root / safe_rel(rel, what)
    probe = path.parent
    while not probe.exists() and probe != root:
        probe = probe.parent
    if not probe.resolve().is_relative_to(root) or path.is_symlink():
        raise SystemExit(f"refusing {what} {rel!r}: it leads outside {root}")
    return path


def record(tree, name):
    """TREE/NAME, one of the tree's own records, refused when it is anything but a regular file or absent: a symlink
    there would carry a read or a write outside the tree."""
    assert name in RESERVED
    path = Path(tree) / name
    if path.is_symlink() or (path.exists() and not path.is_file()):
        raise SystemExit(f"refusing {path}: a tree's {name} must be a regular file")
    return path


def outside_repo(path, what):
    """PATH resolved, refused when it is the repository, inside it, or holds it (AGENTS.md rule 5; toolchain/build.sh
    refuses the same of its paths)."""
    p = Path(os.path.expanduser(str(path))).resolve()
    if p.is_relative_to(REPO.resolve()):
        raise SystemExit(f"refusing {what} {p}: it is inside the repository; builds live outside it")
    if REPO.resolve().is_relative_to(p):
        raise SystemExit(f"refusing {what} {p}: it holds the repository; builds live beside it, not around it")
    return p


def resolve_commit(commit):
    """A commit-ish as the full commit id it names now, so a recorded input cannot move with a branch."""
    run = subprocess.run(["git", "-C", str(REPO), "rev-parse", "--verify", "--quiet", f"{commit}^{{commit}}"],
                         capture_output=True, text=True)
    if run.returncode:
        raise SystemExit(f"no commit {commit!r} in {REPO}")
    return run.stdout.strip()


class RepoView:
    """Repo inputs from the working tree (commit=None) or from a commit (git show)."""

    def __init__(self, commit=None):
        self.commit = commit

    def read(self, rel):
        rel = safe_rel(str(rel).replace(os.sep, "/"), "repository path")
        if self.commit is None:
            path = REPO / rel
            if not path.resolve().is_relative_to(REPO.resolve()):
                raise SystemExit(f"refusing repository path {rel!r}: it leads outside the repository")
            return path.read_bytes()
        return subprocess.run(["git", "-C", str(REPO), "show", f"{self.commit}:{rel}"],
                              check=True, capture_output=True).stdout

    def json(self, rel):
        return json.loads(self.read(rel).decode("utf-8"))

    def label(self):
        return self.commit or "working-tree"


MODES = ("0644", "0755")   # an owned file is a plain source or a script: no setuid, setgid, sticky or group/other write


def owned_rows(view, upto=None):
    """The owned files a tree holds: every one, or those of the layers through UPTO. Every row of owned-files.json is
    checked first, whatever UPTO keeps, and so is every name the series gives an owned file: a row a prefix leaves
    out is still a row of the repository, and a malformed one must not pass for being out of reach."""
    rows = view.json(OWNED_REL)["files"]
    for row in rows:
        safe_rel(row["destination"], "owned destination")
        safe_rel(row["source"], "owned source")
        if row["mode"] not in MODES:
            raise SystemExit(f"refusing owned file {row['destination']!r}: mode {row['mode']!r}, not one of "
                             f"{', '.join(MODES)}")
    dests = [row["destination"] for row in rows]
    if len(set(dests)) != len(dests):
        raise SystemExit(f"refusing: owned-files.json names a destination twice: "
                         f"{sorted({d for d in dests if dests.count(d) > 1})}")
    series = view.json(SERIES_REL)
    named = [(layer["name"], d) for layer in series["layers"] for d in layer.get("owned", [])]
    named += [("split", d) for d in series.get("split", [])]
    missing = [f"{d} (in {name})" for name, d in named if d not in dests]
    if missing:
        raise SystemExit(f"refusing: the series names owned files owned-files.json does not have: {missing}")
    if upto is None:
        return rows
    keep = set()
    layers = {layer["name"]: layer for layer in series["layers"]}
    for name in series_names(view, upto):
        keep |= set(layers[name].get("owned", []))
    return [row for row in rows if row["destination"] in keep]


def install_owned(tree, check_only=False, view=None, upto=None):
    """Install every owned file (LF) and remove files a previous install put in the tree that the manifest no
    longer names, so a deleted owned file cannot linger in a build. Every path is checked before anything changes:
    a destination or a recorded entry that leaves the tree, or two rows with one destination, stops it."""
    view = view or RepoView()
    tree = Path(tree)
    rows = owned_rows(view, upto)
    installed = record(tree, INSTALLED)
    previous = installed.read_text().split() if installed.exists() else []
    dests = [row["destination"] for row in rows]
    plan = [(row, contained(tree, row["destination"], "owned destination"), lf(view.read(row["source"])))
            for row in rows]
    stale = [(rel, contained(tree, rel, f"{INSTALLED} entry")) for rel in sorted(set(previous) - set(dests))]
    changed = []
    for row, dst, data in plan:
        old = dst.read_bytes() if dst.exists() else None
        if old != data:
            changed.append(row["destination"])
            if not check_only:
                dst.parent.mkdir(parents=True, exist_ok=True)
                dst.write_bytes(data)
        if not check_only:
            dst.chmod(int(row["mode"], 8))
    for rel, path in stale:
        if path.exists():
            changed.append("removed " + rel)
            if not check_only:
                path.unlink()
                obj = path.with_suffix(".o")
                if obj.exists() and not obj.is_symlink():
                    obj.unlink()
    if not check_only:
        installed.write_text("\n".join(sorted(dests)) + ("\n" if dests else ""))
    return changed


def tree_hashes(tree, owned_dests, skip):
    """Every upstream file of TREE (neither owned nor excluded nor the tree's own records): rel -> sha256, or
    'link:TARGET' for a symlink."""
    out = {}
    for rel, p in sorted(walk(tree).items()):
        if rel in RESERVED or rel in owned_dests or excluded(rel, skip):
            continue
        out[rel] = "link:" + os.readlink(p) if p.is_symlink() else file_sha(p)
    return out


def tree_changes(tree, recorded, owned_dests, skip):
    """The upstream files create recorded that are now different or gone. A file added since is not seen: one can
    reach a build only through a recorded file (a Makefile, a Kconfig, an #include), or by shadowing a header."""
    changed = []
    for rel, want in recorded.items():
        p = Path(tree) / rel
        if not p.exists() and not p.is_symlink():
            changed.append(f"{rel} (gone)")
        elif ("link:" + os.readlink(p) if p.is_symlink() else file_sha(p)) != want:
            changed.append(rel)
    return changed


def inputs_record(view, pin, parts, upto):
    return {"repo_inputs": view.label(), "upto": upto, "archive_sha256": pin["sha256"],
            "delta_sha256": delta_sha(parts), "owned_manifest_sha256": sha256(view.read(OWNED_REL))}


def make_tree(dest, view, upto=None):
    """DEST made from VIEW's inputs (through layer UPTO): the checked archive, the layers in order, the owned files,
    and the records build checks: MARKER (the inputs) and MANIFEST (every upstream file's hash). Every input is read
    and checked before DEST is made, and a failure after that removes DEST, which this call made: a refused create
    leaves no half-made tree to be taken for one, nor one that stops the next create."""
    dest = outside_repo(dest, "tree")
    if dest.exists():
        raise SystemExit(f"refusing: {dest} exists")
    pin = view.json(pin_rel(view))
    parts = delta(view, upto)
    archive = checked_archive(pin)
    owned = view.json(OWNED_REL)
    for row in owned_rows(view, upto):
        view.read(row["source"])
    dest.mkdir(parents=True)
    try:
        extract_archive(archive, dest)
        for rel, patch in parts:
            if patch.strip():
                run = subprocess.run(["git", "apply", "--whitespace=nowarn", "-p1", "-"], cwd=dest, input=patch,
                                     capture_output=True)
                if run.returncode:
                    raise SystemExit(f"{rel} does not apply: {run.stderr.decode().strip()[:600]}")
        changed = install_owned(dest, view=view, upto=upto)
    except BaseException:
        shutil.rmtree(dest)
        raise
    dests = {row["destination"] for row in owned["files"]}
    hashes = tree_hashes(dest, dests, owned.get("exclude_from_tree", []))
    manifest = (json.dumps(hashes, indent=0, sort_keys=True) + "\n").encode()
    record(dest, MANIFEST).write_bytes(manifest)
    made = dict(inputs_record(view, pin, parts, upto), manifest_sha256=sha256(manifest), files=len(hashes))
    record(dest, MARKER).write_text(json.dumps(made, indent=1) + "\n")
    return dest, pin, parts, changed


def cmd_create(args):
    view = RepoView(resolve_commit(args.commit) if args.commit else None)
    dest, pin, parts, changed = make_tree(args.dest, view, upto=args.upto)
    print(f"created {dest} from {view.label()}: archive {pin['sha256'][:12]}, {len(parts)} layers "
          f"{delta_sha(parts)[:12]}, {len(changed)} owned files installed")


def tree_inputs(tree, override=None):
    """(the repo view a tree was created from, create's record). A tree create did not make is refused."""
    marker = record(tree, MARKER)
    if not marker.exists():
        raise SystemExit(f"{tree} has no {MARKER}: make trees with kernel-tree.py create")
    made = json.loads(marker.read_text())
    label = override or made["repo_inputs"]
    return RepoView(None if label == "working-tree" else label), made


def cmd_sync(args):
    view, made = tree_inputs(args.tree, args.commit)
    changed = install_owned(Path(args.tree), check_only=args.check, view=view, upto=made.get("upto"))
    verb = "would change" if args.check else "installed"
    print(f"{verb} {len(changed)} owned files")
    for c in changed:
        print("  ", c)
    if args.check and changed:
        sys.exit(1)


def image_target(config):
    """the make target an identity's configuration builds: xipImage for a kernel read in place"""
    return "xipImage" if "CONFIG_XIP_KERNEL=y" in Path(config).read_text().splitlines() else "Image"


def run_dir(args):
    """A new directory for this run's evidence: --out (absent or empty), or $P2NUX_BUILD/out/IDENTITY/<UTC time>.
    A recorded run is never overwritten (AGENTS.md rule 4)."""
    if args.out:
        out = outside_repo(args.out, "build output")
        if out.exists() and not out.is_dir():
            raise SystemExit(f"refusing: {out} is not a directory; --out names a new or empty directory")
        if out.exists() and any(out.iterdir()):
            raise SystemExit(f"refusing: {out} already holds a run; every run gets a new directory")
    else:
        out = outside_repo(paths.build_path("out", args.identity, time.strftime("%Y%m%dT%H%M%SZ", time.gmtime())),
                           "build output")
        if out.exists():
            raise SystemExit(f"refusing: {out} exists; wait a second and run again")
    out.mkdir(parents=True, exist_ok=True)
    return out


def git_out(*a):
    run = subprocess.run(["git", "-C", str(REPO), *a], capture_output=True, text=True)
    if run.returncode:
        # A gate that passes because it did not look is worse than no gate.
        raise SystemExit(f"git {' '.join(a)} could not read the repository, so the build's provenance cannot be "
                         f"recorded:\n{run.stderr}")
    return run.stdout


def tool_identity(cross, env):
    """The toolchain as run: its version lines, and the sha256 of the driver, compiler proper, assembler and linker."""
    version = lambda tool: subprocess.run([f"{cross}{tool}", "--version"], env=env, capture_output=True,
                                          text=True).stdout.splitlines()[0]
    found = {}
    for name in ("gcc", "as", "ld"):
        where = shutil.which(f"{cross}{name}", path=env["PATH"])
        if where:
            found[f"{cross}{name}"] = file_sha(where)
    cc1 = subprocess.run([f"{cross}gcc", "-print-prog-name=cc1"], env=env, capture_output=True, text=True).stdout.strip()
    if cc1 and Path(cc1).is_file():
        found["cc1"] = file_sha(cc1)
    return version("gcc"), version("ld"), found


def cmd_build(args):
    ident_path = Path(args.identity) if args.identity.endswith(".json") else IDENT / f"{args.identity}.json"
    ident = load(ident_path)
    args.identity = ident_path.stem
    out = run_dir(args)
    result = {"tool": "tools/kernel-tree.py build", "identity": args.identity, "status": "failed",
              "stage": "inputs", "matches_expected": False}

    def write():
        (out / "RESULT.json").write_text(json.dumps(result, indent=2) + "\n")

    try:
        build(args, ident, ident_path, out, result)
    except SystemExit as stop:
        if result["status"] == "failed":
            result["error"] = str(stop.code)
            write()
            raise SystemExit(f"{stop.code}\n(the failed run is recorded in {out}/RESULT.json)")
        raise
    except Exception as crash:
        result["error"] = repr(crash)
        write()
        raise
    write()
    print(json.dumps({k: result.get(k) for k in ("identity", "status", "image_bytes", "image_sha256", "warnings",
                                                 "tree_verified", "tree_fresh", "matches_expected", "build_seconds")},
                     indent=2))
    if not result["tree_fresh"]:
        print(f"warning: {args.tree} was built before this run: its hash is no evidence for an identity's expect; "
              f"pin one only from a fresh tree", file=sys.stderr)
    print(f"run recorded in {out}")
    if result["expected"] and not args.no_pins and not result["matches_expected"]:
        sys.exit(2)


# What a kernel build leaves in its tree. A tree holding none of them was never built: its Image is made from the
# tree's inputs alone, so only such a run may give an identity its expected hash.
BUILT = (".config", "include/config", "include/generated", "vmlinux", "vmlinux.a", "arch/arm/boot/Image",
         "arch/arm/boot/xipImage")


def fresh(tree):
    """Whether TREE was never built: none of a build's outputs (BUILT) is there."""
    return not any((Path(tree) / rel).exists() or (Path(tree) / rel).is_symlink() for rel in BUILT)


def build(args, ident, ident_path, out, result):
    if ident.get("unsupported"):
        raise SystemExit(f"identity {args.identity} does not build on this pin: {ident['unsupported']}")
    exp = ident.get("expect", {})
    if not exp.get("image_sha256") and not getattr(args, "no_expect", False):
        raise SystemExit(f"identity {args.identity} has no expected hash; a first measurement is built with "
                         f"--no-expect, from a fresh tree")
    if "initramfs" in ident:
        raise SystemExit(f"identity {args.identity} names an initramfs; this repository does not build one yet")
    tree = Path(args.tree).resolve()
    view, made = tree_inputs(tree)
    want = ident.get("tree_commit")
    if want and view.commit != resolve_commit(want):
        raise SystemExit(f"identity {args.identity} is pinned to repo commit {want}; create a tree with: kernel-tree.py create DIR --commit {want}")
    if not want and view.commit is not None:
        raise SystemExit(f"tree was created from commit {view.commit}; identity {args.identity} builds from the working tree")
    pin = view.json(pin_rel(view))
    upto = made.get("upto")
    # An identity names the layers it is built on ("upto"; absent: the whole series), and a tree of other layers is
    # refused: a prefix's config on the whole series, or the reverse, builds an Image no one gated.
    if series_names(view, ident.get("upto")) != series_names(view, upto):
        raise SystemExit(f"identity {args.identity} is built on the layers through {ident.get('upto') or 'the last'}; "
                         f"this tree holds those through {upto or 'the last'}; create one with --upto")
    parts = delta(view, upto)
    now = inputs_record(view, pin, parts, upto)
    moved = [k for k in ("archive_sha256", "delta_sha256", "owned_manifest_sha256") if made.get(k) != now[k]]
    if moved:
        raise SystemExit(f"the repository's inputs changed since this tree was created ({', '.join(moved)}); "
                         f"create a new tree")
    owned = view.json(OWNED_REL)

    result["stage"] = "tree"
    stale = install_owned(tree, check_only=True, view=view, upto=upto)
    if stale:
        raise SystemExit(f"tree is out of sync with repo owned files ({len(stale)}); run: kernel-tree.py sync {tree}")
    manifest = record(tree, MANIFEST).read_bytes()
    if sha256(manifest) != made["manifest_sha256"]:
        raise SystemExit(f"{tree}/{MANIFEST} is not the one create wrote")
    changed = tree_changes(tree, json.loads(manifest), {row["destination"] for row in owned["files"]},
                           owned.get("exclude_from_tree", []))
    if changed and not args.dev_tree:
        raise SystemExit(f"{len(changed)} upstream files differ from what create recorded, e.g. {changed[:5]}; "
                         f"fold them into a layer and create a new tree, or build with --dev-tree")
    result.update(tree_verified=not changed, tree_changed=changed[:50], tree_changed_count=len(changed))
    result["tree_fresh"] = fresh(tree)
    if not exp.get("image_sha256") and not result["tree_fresh"]:
        raise SystemExit(f"{tree} was built before, and identity {args.identity} has no expected hash: a first "
                         f"measurement is made from a fresh tree (kernel-tree.py create)")

    result["stage"] = "toolchain"
    if args.toolchain_bin:
        pin = dict(pin, toolchain_bin=args.toolchain_bin)
    env = dict(os.environ)
    env["PATH"] = str(paths.expand(pin["toolchain_bin"])) + os.pathsep + env["PATH"]
    cross = pin["cross_compile"]
    compiler, linker, binaries = tool_identity(cross, env)
    if f"{compiler}, {linker}" != pin["toolchain_version"]:
        raise SystemExit(f"the toolchain is '{compiler}, {linker}'; the pin wants '{pin['toolchain_version']}'")
    # PAHOLE= : Kconfig records the host's pahole version (CONFIG_PAHOLE_VERSION); the identities pin 0, so a host
    # that has pahole installed must not change the config. No identity enables BTF, the only user of pahole.
    make = ["make", "ARCH=arm", f"CROSS_COMPILE={cross}", "PAHOLE="]

    result["stage"] = "configure"
    # the identity's configuration, a repository path read like every other input: from the pinned commit when the
    # identity pins one, else from the working tree
    cfg_rel = safe_rel(ident["config"], "identity config")
    cfg = view.read(cfg_rel)
    (tree / ".config").write_bytes(cfg)
    r = subprocess.run(make + ["olddefconfig"], cwd=tree, env=env, stdout=subprocess.DEVNULL)
    if r.returncode:
        raise SystemExit("make olddefconfig failed")
    if (tree / ".config").read_text().splitlines() != cfg.decode().splitlines():
        shutil.copy(tree / ".config", out / "config.after-olddefconfig")
        raise SystemExit(f"olddefconfig changed the identity config; see {out}/config.after-olddefconfig")

    pins = {} if args.no_pins else ident.get("kbuild", {})
    env.update(pins)
    # The tree's own path never reaches an Image. A configuration that builds debug info records the compilation
    # directory in it, and vmlinux's build-id, which the Image carries, hashes that: two fresh trees of one identity
    # differed in those 20 bytes (layer 0's mps2_defconfig, 2026-11-01). Mapped to ".", in debug info only (__FILE__
    # stays as kbuild writes it); a build without debug info is unchanged.
    for var, flag in (("KCFLAGS", f"-fdebug-prefix-map={tree}=."), ("KAFLAGS", f"-Wa,--debug-prefix-map={tree}=.")):
        env[var] = f"{env[var]} {flag}" if env.get(var) else flag
    target = image_target(tree / ".config")

    result["stage"] = "compile"
    started = time.time()
    with open(out / "build.log", "wb") as log:
        r = subprocess.run(make + [f"-j{args.jobs or os.cpu_count()}", target], cwd=tree, env=env, stdout=log,
                           stderr=subprocess.STDOUT)
    if r.returncode:
        raise SystemExit(f"build failed; see {out}/build.log")

    result["stage"] = "collect"
    image = tree / "arch/arm/boot" / target
    shutil.copy(image, out / "Image")
    shutil.copy(tree / ".config", out / "kernel.config")
    nm = subprocess.run([f"{cross}nm", "-S", str(tree / "vmlinux")], env=env, check=True, capture_output=True, text=True).stdout
    (out / "symbols.txt").write_text(nm)
    objnm = subprocess.run([f"{cross}nm", "-A", "-S", "--defined-only", "vmlinux.a"], cwd=tree, env=env,
                           check=True, capture_output=True, text=True).stdout
    (out / "object-symbols.txt").write_text(objnm)
    sections = subprocess.run([f"{cross}size", "-A", str(tree / "vmlinux")], env=env, check=True, capture_output=True, text=True).stdout
    (out / "sections.txt").write_text(sections)
    (out / "ledger.json").write_text(json.dumps(make_ledger(out), indent=1) + "\n")
    warnings = sum(1 for line in (out / "build.log").read_text(errors="replace").splitlines() if ": warning:" in line)
    result.update({
        "repo_head": git_out("rev-parse", "HEAD").strip(),
        "repo_inputs": view.label(),
        "repo_dirty": git_out("status", "--porcelain").splitlines(),
        "builder_sha256": {rel: file_sha(REPO / rel) for rel in BUILDER},
        "identity_sha256": file_sha(ident_path),
        "config": cfg_rel,
        "config_sha256": sha256(cfg),
        "tree_record": made,
        "delta": [rel for rel, _data in parts],
        "image_target": target,
        "kbuild_pins": pins,
        "toolchain_bin": str(paths.expand(pin["toolchain_bin"])),
        "compiler": compiler,
        "linker": linker,
        "toolchain_sha256": binaries,
        "make": subprocess.run(["make", "--version"], capture_output=True, text=True).stdout.splitlines()[0],
        "warnings": warnings,
        "image_bytes": image.stat().st_size,
        "image_sha256": file_sha(image),
        "build_seconds": round(time.time() - started, 1),
        "expected": exp,
    })
    result["matches_expected"] = (not args.no_pins and bool(exp) and result["tree_verified"]
                                  and exp.get("image_sha256") == result["image_sha256"])
    result["status"] = "built"
    del result["stage"]


NM_ROW = re.compile(r"^(?:[0-9a-fA-F]+ (?:[0-9a-fA-F]+ )?[A-Za-z?] \S+| +[Uuvw] \S+)$")


def symbols(out_dir):
    """Multiset of (name, type, size) from vmlinux; statics with the same name are kept apart. Names, types and sizes
    only: two functions of one size compare equal whatever their instructions. A line nm -S does not write, or a file
    with no sized symbol, is refused: a comparison that measured nothing must not pass."""
    from collections import Counter
    rows = Counter()
    path = Path(out_dir) / "symbols.txt"
    if not path.is_file():
        raise SystemExit(f"{path}: missing")
    for n, line in enumerate(path.read_text().splitlines(), 1):
        if not NM_ROW.match(line):
            raise SystemExit(f"{path}:{n}: not a line of nm -S output: {line[:80]!r}")
        parts = line.split()
        if len(parts) == 4:
            _, size, kind, name = parts
            rows[(name, kind, int(size, 16))] += 1
    if not rows:
        raise SystemExit(f"{path}: no sized symbol; nothing to compare")
    return rows


def object_symbols(out_dir, patterns):
    """(name, size) pairs defined by linked objects whose path matches an allowed pattern."""
    allowed = set()
    path = Path(out_dir) / "object-symbols.txt"
    if not patterns:
        return allowed
    if not path.is_file():
        raise SystemExit(f"{path}: missing, and the allow-list names objects")
    for line in path.read_text().splitlines():
        head, _, rest = line.rpartition(":")
        obj = head.split(":", 1)[1] if ":" in head else head
        parts = rest.split()
        if len(parts) == 4 and any(fnmatch.fnmatch(obj, pat) for pat in patterns):
            allowed.add((parts[3], int(parts[1], 16)))  # type can change at link (rodata -> data)
    return allowed


CLASS = {"T": "text", "t": "text", "W": "text", "w": "text", "R": "rodata", "r": "rodata",
         "D": "data", "d": "data", "G": "data", "g": "data", "B": "bss", "b": "bss", "S": "bss", "s": "bss"}


def make_ledger(out_dir, depth=4):
    """Bytes per subsystem (object dir) and class, attributed from linked symbols to defining objects."""
    out_dir = Path(out_dir)
    by_key = {}
    for line in (out_dir / "object-symbols.txt").read_text().splitlines():
        head, _, rest = line.rpartition(":")
        obj = head.split(":", 1)[1] if ":" in head else head
        parts = rest.split()
        if len(parts) == 4:
            by_key.setdefault((parts[3], int(parts[1], 16)), set()).add(obj)
    groups, unattributed, ambiguous = {}, {}, {}
    for (name, kind, size), count in symbols(out_dir).items():
        cls = CLASS.get(kind, "other")
        objs = by_key.get((name, size), set())
        total = size * count
        if len(objs) == 1:
            obj = next(iter(objs))
            group = "/".join(os.path.dirname(obj).split("/")[:depth]) or "(top)"
            g = groups.setdefault(group, {})
            g[cls] = g.get(cls, 0) + total
        elif objs:
            ambiguous[cls] = ambiguous.get(cls, 0) + total
        else:
            unattributed[cls] = unattributed.get(cls, 0) + total
    secs = {}
    for line in (out_dir / "sections.txt").read_text().splitlines():
        parts = line.split()
        if len(parts) >= 3 and parts[0].startswith(".") and parts[1].isdigit():
            secs[parts[0]] = int(parts[1])
    for g in groups.values():
        g["total"] = sum(v for k, v in g.items() if k != "total")
    return {
        "image_bytes": (out_dir / "Image").stat().st_size,
        "sections": secs,
        "attributed_bytes": sum(g["total"] for g in groups.values()),
        "ambiguous_bytes": ambiguous,
        "unattributed_bytes": unattributed,
        "groups": dict(sorted(groups.items(), key=lambda kv: -kv[1]["total"])),
        "note": "Symbol sizes only: alignment padding and anonymous literals are not attributed; compare coverage via sections.",
    }


def cmd_ledger(args):
    a = make_ledger(args.out)
    if not args.compare:
        print(f"Image {a['image_bytes']} B; attributed {a['attributed_bytes']} B; sections {a['sections']}")
        for name, g in list(a["groups"].items())[: args.top]:
            print(f"  {name:36} {g['total']:8}  " + " ".join(f"{k}={v}" for k, v in g.items() if k != "total"))
        return
    b = make_ledger(args.compare)
    print(f"Image {a['image_bytes']} -> {b['image_bytes']} B ({b['image_bytes'] - a['image_bytes']:+})")
    names = set(a["groups"]) | set(b["groups"])
    rows = sorted(((b["groups"].get(n, {}).get("total", 0) - a["groups"].get(n, {}).get("total", 0), n) for n in names), key=lambda r: -abs(r[0]))
    for change, n in rows[: args.top]:
        if change:
            print(f"  {n:36} {a['groups'].get(n, {}).get('total', 0):8} -> {b['groups'].get(n, {}).get('total', 0):8} ({change:+})")


INITCALL_RE = re.compile(r"^(__initcall__kmod_\w+?)__\d+_\d+_([A-Za-z_]\w*)$")


def cmd_symdiff(args):
    """B may differ from A only in symbols named by the allow-list or defined by allowed objects."""
    a, b = symbols(args.a), symbols(args.b)
    allow = load(args.allow)
    names = allow.get("allowed_symbol_patterns", [])
    objs = allow.get("allowed_object_patterns", [])
    from_objs = object_symbols(args.a, objs) | object_symbols(args.b, objs)
    removed = sorted((a - b).elements())
    added = sorted((b - a).elements())
    # an initcall's name carries __COUNTER__ and __LINE__; only those two are normalized
    norm = lambda n: INITCALL_RE.sub(r"\1__N_N_\2", n)
    hit = lambda sym, pat: fnmatch.fnmatch(norm(sym), norm(pat))
    ok = lambda t: any(hit(t[0], pat) for pat in names) or (t[0], t[2]) in from_objs
    bad = sorted({t for t in removed + added if not ok(t)})
    # an entry that allows no difference is a widening nothing checks: the list names exactly what differs
    differs = {(t[0], t[2]) for t in removed + added}
    unused = [pat for pat in names if not any(hit(t[0], pat) for t in removed + added)]
    unused += [pat for pat in objs if not (object_symbols(args.a, [pat]) | object_symbols(args.b, [pat])) & differs]
    fmt = lambda ts: [f"{n} {k} {s}" for n, k, s in ts]
    report = {"removed_from_a": fmt(removed), "added_in_b": fmt(added), "not_allowed": fmt(bad),
              "unused_patterns": unused, "allowed_symbol_patterns": names, "allowed_object_patterns": objs}
    brief = {k: (v if len(v) <= 30 else v[:30] + [f"... {len(v) - 30} more"]) for k, v in report.items() if k != "allowed_object_patterns"}
    print(json.dumps(brief, indent=1))
    if args.json_out:
        Path(args.json_out).write_text(json.dumps(report, indent=1) + "\n")
    sys.exit(1 if bad or unused else 0)


def walk(root):
    rows = {}
    for r, dirs, files in os.walk(root):
        for name in files + [d for d in dirs if os.path.islink(os.path.join(r, d))]:
            p = Path(r) / name
            rows[p.relative_to(root).as_posix()] = p
    return rows


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("create"); p.add_argument("dest")
    p.add_argument("--commit", help="take the repository's inputs from this commit")
    p.add_argument("--upto", help="the layers through this one only (0: none)")
    p.set_defaults(fn=cmd_create)
    p = sub.add_parser("sync"); p.add_argument("tree"); p.add_argument("--check", action="store_true")
    p.add_argument("--commit", help="override the inputs recorded by create (commit or 'working-tree')")
    p.set_defaults(fn=cmd_sync)
    p = sub.add_parser("ledger"); p.add_argument("out"); p.add_argument("--compare", help="second build output dir")
    p.add_argument("--top", type=int, default=25); p.set_defaults(fn=cmd_ledger)
    p = sub.add_parser("symdiff"); p.add_argument("a"); p.add_argument("b")
    p.add_argument("--allow", required=True, help="JSON with allowed_symbol_patterns and allowed_object_patterns")
    p.add_argument("--json-out")
    p.set_defaults(fn=cmd_symdiff)
    p = sub.add_parser("build"); p.add_argument("tree"); p.add_argument("identity")
    p.add_argument("--out", help="this run's directory (absent or empty; default $P2NUX_BUILD/out/IDENTITY/<time>)")
    p.add_argument("--no-pins", action="store_true", help="do not pin KBUILD timestamp/version/user/host")
    p.add_argument("--jobs", type=int, help="make -j (default: every CPU); the Image does not depend on it")
    p.add_argument("--toolchain-bin", help="use this FDPIC toolchain bin dir instead of the pinned one (recorded in RESULT)")
    p.add_argument("--dev-tree", action="store_true",
                   help="build a tree whose upstream files were edited since create; recorded, and never a match")
    p.add_argument("--no-expect", action="store_true",
                   help="build an identity that has no expected hash yet (a first measurement, from a fresh tree)")
    p.set_defaults(fn=cmd_build)
    args = ap.parse_args()
    args.fn(args)


if __name__ == "__main__":
    main()
