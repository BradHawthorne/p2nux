#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Bradley Hawthorne
"""The kernel tree: created from the pinned kernel.org archive and this repository, built as an identity.

The repository is the only source of what changes upstream Linux. The pin is found by shape, so a re-pin renames it:
  kernel/tree/linux-*.pin.json        the pinned kernel.org archive and the cross toolchain
  kernel/layers/series.json           the delta: ordered layers, kernel/layers/<name>.patch (tools/kernel-layers.py)
  kernel/tree/owned-files.json        repository files installed whole into the tree (one owner each, LF)
  kernel/identities/<name>.json       a build: its .config, its KBUILD pins, its expected hashes

Commands:
  create DEST                 extract the archive, apply the layers in order, install the owned files (DEST must not
                              exist)
  create DEST --commit C      the same, with the repository's inputs taken from commit C
  sync TREE                   reinstall the owned files into TREE; report what changed
  build TREE IDENTITY [--out DIR] [--no-pins] [--toolchain-bin DIR]
                              configure, build the Image, write RESULT.json, compare with the expected hashes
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

from bench import paths

REPO = Path(__file__).resolve().parent.parent

TREE_DIR = REPO / "kernel" / "tree"
OWNED = TREE_DIR / "owned-files.json"
OWNED_REL = "kernel/tree/owned-files.json"
SERIES_REL = "kernel/layers/series.json"
IDENT = REPO / "kernel" / "identities"


def delta(view=None):
    """The delta to upstream for this view, in apply order: [(rel, bytes)], the series' layers."""
    view = view or RepoView()
    series = view.json(SERIES_REL)
    rels = [f"kernel/layers/{layer['name']}.patch" for layer in series["layers"]]
    return [(rel, view.read(rel)) for rel in rels]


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


def extract_archive(archive, dest):
    """Unpack a kernel.org tarball. Releases are .tar.xz; an -rc snapshot is .tar.gz."""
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
    return sha256(Path(path).read_bytes())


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


class RepoView:
    """Repo inputs from the working tree (commit=None) or from a commit (git show)."""

    def __init__(self, commit=None):
        self.commit = commit

    def read(self, rel):
        rel = str(rel).replace(os.sep, "/")
        if self.commit is None:
            return (REPO / rel).read_bytes()
        return subprocess.run(["git", "-C", str(REPO), "show", f"{self.commit}:{rel}"],
                              check=True, capture_output=True).stdout

    def json(self, rel):
        return json.loads(self.read(rel).decode("utf-8"))

    def label(self):
        return self.commit or "working-tree"


def install_owned(tree, check_only=False, view=None):
    """Install every owned file (LF) and remove files a previous install put in the tree
    that the manifest no longer names, so a deleted owned file cannot linger in a build."""
    view = view or RepoView()
    owned = view.json(OWNED_REL)
    installed = Path(tree) / ".p2nux-owned"
    previous = set(installed.read_text().split()) if installed.exists() else set()
    current = {row["destination"] for row in owned["files"]}
    changed = []
    for row in owned["files"]:
        data = lf(view.read(row["source"]))
        dst = Path(tree) / row["destination"]
        old = dst.read_bytes() if dst.exists() else None
        if old != data:
            changed.append(row["destination"])
            if not check_only:
                dst.parent.mkdir(parents=True, exist_ok=True)
                dst.write_bytes(data)
        if not check_only:
            dst.chmod(int(row["mode"], 8))
    for stale in sorted(previous - current):
        path = Path(tree) / stale
        if path.exists():
            changed.append("removed " + stale)
            if not check_only:
                path.unlink()
                obj = path.with_suffix(".o")
                if obj.exists():
                    obj.unlink()
    if not check_only:
        installed.write_text("\n".join(sorted(current)) + ("\n" if current else ""))
    return changed


def toolchain_env(pin):
    env = dict(os.environ)
    env["PATH"] = str(paths.expand(pin["toolchain_bin"])) + os.pathsep + env["PATH"]
    return env


def cmd_create(args):
    view = RepoView(args.commit)
    pin = view.json(pin_rel(view))
    parts = delta(view)
    dest = Path(args.dest).resolve()
    if dest.exists():
        raise SystemExit(f"refusing: {dest} exists")
    archive = paths.expand(pin["archive"])
    got = file_sha(archive)
    if got != pin["sha256"]:
        raise SystemExit(f"archive sha256 {got} != pinned {pin['sha256']}")
    dest.mkdir(parents=True)
    extract_archive(archive, dest)
    for _rel, patch in parts:
        if patch.strip():
            subprocess.run(["git", "apply", "--whitespace=nowarn", "-p1", "-"], cwd=dest, input=patch, check=True)
    changed = install_owned(dest, view=view)
    (dest / ".p2nux-tree").write_text(json.dumps({"repo_inputs": view.label()}) + "\n")
    print(f"created {dest} from {view.label()}: archive {pin['sha256'][:12]}, {len(parts)} layers "
          f"{delta_sha(parts)[:12]}, {len(changed)} owned files installed")


def tree_view(tree, override=None):
    """The repo inputs a tree was created from (recorded by create), unless overridden."""
    if override:
        return RepoView(None if override == "working-tree" else override)
    marker = Path(tree) / ".p2nux-tree"
    label = json.loads(marker.read_text())["repo_inputs"] if marker.exists() else "working-tree"
    return RepoView(None if label == "working-tree" else label)


def cmd_sync(args):
    changed = install_owned(Path(args.tree), check_only=args.check, view=tree_view(args.tree, args.commit))
    verb = "would change" if args.check else "installed"
    print(f"{verb} {len(changed)} owned files")
    for c in changed:
        print("  ", c)
    if args.check and changed:
        sys.exit(1)


def image_target(config):
    """the make target an identity's configuration builds: xipImage for a kernel read in place"""
    return "xipImage" if "CONFIG_XIP_KERNEL=y" in Path(config).read_text().splitlines() else "Image"


def cmd_build(args):
    ident_path = Path(args.identity) if args.identity.endswith(".json") else IDENT / f"{args.identity}.json"
    ident = load(ident_path)
    args.identity = ident_path.stem
    if "initramfs" in ident:
        raise SystemExit(f"identity {args.identity} names an initramfs; this repository does not build one yet")
    tree = Path(args.tree).resolve()
    view = tree_view(tree)
    want = ident.get("tree_commit")
    if want and view.commit != want:
        raise SystemExit(f"identity {args.identity} is pinned to repo commit {want}; create a tree with: kernel-tree.py create DIR --commit {want}")
    if not want and view.commit is not None:
        raise SystemExit(f"tree was created from commit {view.commit}; identity {args.identity} builds from the working tree")
    pin = view.json(pin_rel(view))
    parts = delta(view)
    out = (Path(os.path.expanduser(args.out)) if args.out else paths.build_path("out", args.identity)).resolve()
    if out.is_relative_to(REPO.resolve()):
        raise SystemExit("refusing to write build output inside the repo; use --out outside it")
    out.mkdir(parents=True, exist_ok=True)
    if args.toolchain_bin:
        pin = dict(pin, toolchain_bin=args.toolchain_bin)
    env = toolchain_env(pin)
    cross = pin["cross_compile"]
    # PAHOLE= : Kconfig records the host's pahole version (CONFIG_PAHOLE_VERSION); the identities pin 0, so a host
    # that has pahole installed must not change the config. No identity enables BTF, the only user of pahole.
    make = ["make", "ARCH=arm", f"CROSS_COMPILE={cross}", "PAHOLE="]
    compiler = subprocess.run([f"{cross}gcc", "--version"], env=env, capture_output=True, text=True).stdout.splitlines()[0]
    linker = subprocess.run([f"{cross}ld", "--version"], env=env, capture_output=True, text=True).stdout.splitlines()[0]
    if f"{compiler}, {linker}" != pin["toolchain_version"]:
        raise SystemExit(f"the toolchain is '{compiler}, {linker}'; the pin wants '{pin['toolchain_version']}'")

    stale = install_owned(tree, check_only=True, view=view)
    if stale:
        raise SystemExit(f"tree is out of sync with repo owned files ({len(stale)}); run: kernel-tree.py sync {tree}")

    cfg_src = REPO / ident["config"]
    shutil.copy(cfg_src, tree / ".config")
    subprocess.run(make + ["olddefconfig"], cwd=tree, env=env, check=True, stdout=subprocess.DEVNULL)
    if (tree / ".config").read_text().splitlines() != cfg_src.read_text().splitlines():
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
    started = time.time()
    with open(out / "build.log", "wb") as log:
        r = subprocess.run(make + [f"-j{args.jobs or os.cpu_count()}", target], cwd=tree, env=env, stdout=log,
                           stderr=subprocess.STDOUT)
    if r.returncode:
        raise SystemExit(f"build failed; see {out}/build.log")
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
    head_run = subprocess.run(["git", "-C", str(REPO), "rev-parse", "HEAD"], capture_output=True, text=True)
    status_run = subprocess.run(["git", "-C", str(REPO), "status", "--porcelain", "--", "kernel"],
                                capture_output=True, text=True)
    if head_run.returncode or status_run.returncode:
        # A gate that passes because it did not look is worse than no gate.
        raise SystemExit("git could not read the repository, so the build's provenance cannot be recorded:\n"
                         + head_run.stderr + status_run.stderr)
    head = head_run.stdout.strip()
    dirty = bool(status_run.stdout.strip())
    exp = ident.get("expect", {})
    result = {
        "tool": "tools/kernel-tree.py build",
        "identity": args.identity,
        "repo_head": head,
        "repo_inputs": view.label(),
        "repo_kernel_paths_dirty": dirty if view.commit is None else False,
        "archive_sha256": pin["sha256"],
        "delta_sha256": delta_sha(parts),
        "delta": [rel for rel, _data in parts],
        "owned_manifest_sha256": sha256(view.read(OWNED_REL)),
        "config_sha256": file_sha(cfg_src),
        "image_target": target,
        "kbuild_pins": pins,
        "toolchain_bin": str(paths.expand(pin["toolchain_bin"])),
        "compiler": compiler,
        "warnings": warnings,
        "image_bytes": image.stat().st_size,
        "image_sha256": file_sha(image),
        "build_seconds": round(time.time() - started, 1),
        "expected": exp,
    }
    result["matches_expected"] = (not args.no_pins and bool(exp) and exp.get("image_sha256") == result["image_sha256"])
    (out / "RESULT.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps({k: result[k] for k in ("identity", "image_bytes", "image_sha256", "warnings", "matches_expected",
                                             "build_seconds")}, indent=2))
    if exp and not args.no_pins and not result["matches_expected"]:
        sys.exit(2)


def symbols(out_dir):
    """Multiset of (name, type, size) from vmlinux; statics with the same name are kept apart."""
    from collections import Counter
    rows = Counter()
    for line in (Path(out_dir) / "symbols.txt").read_text().splitlines():
        parts = line.split()
        if len(parts) == 4:
            _, size, kind, name = parts
            rows[(name, kind, int(size, 16))] += 1
    return rows


def object_symbols(out_dir, patterns):
    """(name, size) pairs defined by linked objects whose path matches an allowed pattern."""
    allowed = set()
    path = Path(out_dir) / "object-symbols.txt"
    if not patterns or not path.exists():
        return allowed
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
    allow = load(args.allow) if args.allow else {}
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
            rows[str(p.relative_to(root))] = p
    return rows


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("create"); p.add_argument("dest")
    p.add_argument("--commit", help="take the repository's inputs from this commit")
    p.set_defaults(fn=cmd_create)
    p = sub.add_parser("sync"); p.add_argument("tree"); p.add_argument("--check", action="store_true")
    p.add_argument("--commit", help="override the inputs recorded by create (commit or 'working-tree')")
    p.set_defaults(fn=cmd_sync)
    p = sub.add_parser("ledger"); p.add_argument("out"); p.add_argument("--compare", help="second build output dir")
    p.add_argument("--top", type=int, default=25); p.set_defaults(fn=cmd_ledger)
    p = sub.add_parser("symdiff"); p.add_argument("a"); p.add_argument("b")
    p.add_argument("--allow", help="JSON with allowed_symbol_patterns"); p.add_argument("--json-out")
    p.set_defaults(fn=cmd_symdiff)
    p = sub.add_parser("build"); p.add_argument("tree"); p.add_argument("identity"); p.add_argument("--out")
    p.add_argument("--no-pins", action="store_true", help="do not pin KBUILD timestamp/version/user/host")
    p.add_argument("--jobs", type=int, help="make -j (default: every CPU); the Image does not depend on it")
    p.add_argument("--toolchain-bin", help="use this FDPIC toolchain bin dir instead of the pinned one (recorded in RESULT)")
    p.set_defaults(fn=cmd_build)
    args = ap.parse_args()
    args.fn(args)


if __name__ == "__main__":
    main()
