#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""Upstream copies of the kernel layers: a series built in a clean kernel git tree, then checked.

A plan (kernel/upstream/<series>.json) cuts layers into patches, by file and, within a layer's patch, by hunk:
  "from"           the author line every patch carries
  "prerequisites"  [{"layer", "paths"}]: applied to the base before the series, not exported (fixes sent ahead)
  "patches"        [{"layer", "paths", "message"}]: in order; "message" is a file whose first line is the subject
A path is a file the layer changes or an owned file it installs; "FILE#2,3" takes only those hunks of the layer's
diff of FILE (counted from 1). Every file and hunk of a layer the plan names is taken exactly once.

Commands:
  export PLAN OUT [--base-git DIR --base-ref REF]
      OUT/tree: the base (the pinned archive, or REF of the kernel git tree DIR) with one commit per patch;
      on another base each patch merges three ways from the pinned archive's blobs: a conflict where both sides
      only added lines at one place keeps the base's lines then the patch's (listed, OUT/merged.json); any other
      conflict stops it;
      OUT/patches: git format-patch of the series; OUT/report.json: each patch's checks. Exit 1 if a check fails.
  check OUT       the checks again on OUT/patches, after a hand edit of OUT/tree's commits has been re-exported
  build OUT IDENTITY [--jobs N] [--w1]
      every prefix of the series built: the base with the prerequisites, then each patch, in OUT/tree, with the
      identity's configuration through olddefconfig and the pinned toolchain, incrementally in OUT/build;
      OUT/builds.json has each prefix's exit and warnings, OUT/build-NN.log its log. Exit 1 if a prefix fails.

The checks: no internal reference (a record, an ADR, a run directory, this project's name, a repository trailer, a
lab switch) in a message or an added line, and checkpatch.pl --strict --no-signoff from the base tree. The owner's
Signed-off-by is added by him, never here.
"""
import argparse
import fnmatch
import importlib.util
import json
import re
import shutil
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
_spec = importlib.util.spec_from_file_location("kernel_tree", REPO / "tools" / "kernel-tree.py")
kt = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(kt)

# What may not reach a patch: each with the reason it is shown.
LEAKS = [
    (re.compile(r"\bADR-\d+"), "an ADR"),
    (re.compile(r"\bregate\b", re.I), "the regate"),
    (re.compile(r"p2nux|p2linux", re.I), "this project's name"),
    (re.compile(r"\b(?:design|docs)/[\w./-]+"), "a repository path"),
    (re.compile(r"\bcaptures?/"), "a capture path"),
    (re.compile(r"\b(?:Assisted-by|Co-Authored-By|Claude-Session):", re.I), "a repository trailer"),
    (re.compile(r"\bCONFIG_FRUITJAM_DEV\b|\bFRUITJAM_DEV\b"), "a lab switch"),
    (re.compile(r"\bTEST ONLY\b"), "a test-only change"),
    (re.compile(r"(?<![\w.])(?<![A-Za-z]-)[A-Z]\d{1,2}[a-z]?:(?![\d/\\])"), "a step tag"),
]


def run(cmd, cwd=None, data=None, check=True):
    r = subprocess.run(cmd, cwd=cwd, input=data, capture_output=True)
    if check and r.returncode:
        raise SystemExit(f"{' '.join(map(str, cmd))}: {r.stderr.decode(errors='replace').strip()[:800]}")
    return r


def git(tree, *a, data=None, check=True):
    return run(["git", "-C", str(tree), *a], data=data, check=check)


def split_diff(patch):
    """A layer's patch as {file: (header, [hunk, ...])}, in order."""
    files = {}
    for part in re.split(r"(?m)^(?=diff --git )", patch.decode()):
        if not part.startswith("diff --git "):
            continue
        name = part.split("\n", 1)[0].split(" b/", 1)[1]
        pieces = re.split(r"(?m)^(?=@@ )", part)
        files[name] = (pieces[0], pieces[1:])
    return files


def layer_parts(view, layer):
    """A layer's diff split by file, and its owned files {dest: (bytes, mode)}."""
    series = {x["name"]: x for x in view.json(kt.SERIES_REL)["layers"]}
    if layer not in series:
        raise SystemExit(f"no layer {layer}")
    diff = split_diff(view.read(f"kernel/layers/{layer}.patch"))
    rows = {r["destination"]: r for r in view.json(kt.OWNED_REL)["files"]}
    owned = {d: (kt.lf(view.read(rows[d]["source"])), rows[d]["mode"]) for d in series[layer].get("owned", [])}
    return diff, owned


def select(entries, diff, owned):
    """Each entry's paths as (sub-patch bytes, {owned dest: (bytes, mode)}); every file and hunk taken once."""
    taken = {f: [0] * len(h) for f, (_hd, h) in diff.items()}
    taken_owned = dict.fromkeys(owned, 0)
    out = []
    for e in entries:
        patch, files = [], {}
        for spec in e["paths"]:
            name, _, hs = spec.partition("#")
            if hs:
                hits = [name] if name in diff else []
            else:
                hits = [f for f in [*diff, *owned] if fnmatch.fnmatchcase(f, name)]
            if not hits:
                raise SystemExit(f"{spec}: not a file or hunk of layer {e['layer']}")
            for f in hits:
                if f in owned:
                    files[f] = owned[f]
                    taken_owned[f] += 1
                    continue
                header, hunks = diff[f]
                want = {int(x) for x in hs.split(",")} if hs else set(range(1, len(hunks) + 1))
                if not want <= set(range(1, len(hunks) + 1)):
                    raise SystemExit(f"{spec}: {f} has hunks 1-{len(hunks)}")
                for i in want:
                    taken[f][i - 1] += 1
                # The kept hunks' old-side positions stay true; git apply places each by its context.
                patch.append(header + "".join(h for i, h in enumerate(hunks, 1) if i in want))
        out.append(("".join(patch).encode(), files))
    return out, taken, taken_owned


def coverage_problems(layer, taken, taken_owned):
    probs = []
    for f, counts in taken.items():
        for i, n in enumerate(counts, 1):
            if n != 1:
                probs.append(f"{layer}: {f}#{i} taken {n} times")
    probs += [f"{layer}: {f} taken {n} times" for f, n in taken_owned.items() if n != 1]
    return probs


CONFLICT = re.compile(r"<<<<<<< [^\n]*\n(.*?)\|\|\|\|\|\|\| [^\n]*\n(.*?)=======\n(.*?)>>>>>>> [^\n]*\n", re.S)


def both_added(text):
    """TEXT with every diff3 conflict whose base is empty (both sides only added lines at one place) resolved to the
    base's side then the patch's, and the count; None if any conflict has a base, which only a person resolves."""
    blocks = CONFLICT.findall(text)
    if not blocks or any(base for _o, base, _t in blocks) or text.count("<<<<<<< ") != len(blocks):
        return None
    return CONFLICT.sub(lambda m: m.group(1) + m.group(3), text), len(blocks)


def apply_change(tree, patch, files, three_way=False):
    """Apply; return the files whose conflicts were both-added and resolved (the export reports them)."""
    resolved = []
    if patch.strip():
        r = run(["git", "-c", "merge.conflictStyle=diff3", "apply", "--whitespace=nowarn", "-p1",
                 *(["--3way"] if three_way else []), "-"], cwd=tree, data=patch, check=False)
        if r.returncode:
            unmerged = git(tree, "diff", "--name-only", "--diff-filter=U").stdout.decode().split()
            fixed = {f: both_added((tree / f).read_text()) for f in unmerged} if three_way else {}
            if not unmerged or any(v is None for v in fixed.values()):
                raise SystemExit(f"does not apply: {r.stderr.decode(errors='replace').strip()[:800]}")
            for f, (text, _n) in fixed.items():
                (tree / f).write_text(text)
                resolved.append(f)
    for dest, (data, mode) in files.items():
        p = tree / dest
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)
        p.chmod(int(mode, 8))
    git(tree, "add", "-A")
    return resolved


def plan_changes(view, plan):
    """The plan's prerequisites and patches as [(entry, patch, files)], every named layer fully covered."""
    groups = {}
    for kind in ("prerequisites", "patches"):
        for e in plan.get(kind, []):
            groups.setdefault(e["layer"], []).append((kind, e))
    probs, picked = [], {}
    for layer, items in groups.items():
        diff, owned = layer_parts(view, layer)
        sel, taken, taken_owned = select([e for _k, e in items], diff, owned)
        probs += coverage_problems(layer, taken, taken_owned)
        for (kind, e), (patch, files) in zip(items, sel):
            picked[id(e)] = (patch, files)
    if probs:
        raise SystemExit("the plan does not cover its layers exactly once:\n  " + "\n  ".join(probs))
    pre = [(e, *picked[id(e)]) for e in plan.get("prerequisites", [])]
    pats = [(e, *picked[id(e)]) for e in plan["patches"]]
    return pre, pats


def leaks(text):
    found = []
    for n, line in enumerate(text.splitlines(), 1):
        for rx, why in LEAKS:
            if rx.search(line):
                found.append(f"line {n}: {why}: {line.strip()[:100]}")
    return found


def patch_text_for_leaks(mbox):
    """A patch's message and its added lines: what a reader of the series sees as ours."""
    head, _, body = mbox.partition("\n---\n")
    added = [ln[1:] for ln in body.splitlines() if ln.startswith("+") and not ln.startswith("+++")]
    return head.split("\n\n", 1)[-1] + "\n" + "\n".join(added)


def checkpatch(tree, mbox_path):
    r = run(["perl", str(tree / "scripts" / "checkpatch.pl"), "--strict", "--no-signoff", "--no-tree",
             "--terse", "--showfile", str(mbox_path)], check=False)
    lines = r.stdout.decode(errors="replace").splitlines()
    count = {k: sum(1 for ln in lines if f": {k}:" in ln) for k in ("ERROR", "WARNING", "CHECK")}
    return count, [ln for ln in lines if re.search(r": (ERROR|WARNING|CHECK):", ln)]


def check(out):
    tree, pdir = out / "tree", out / "patches"
    report, failed = [], False
    for mbox in sorted(pdir.glob("*.patch")):
        text = mbox.read_text(errors="replace")
        lk = leaks(patch_text_for_leaks(text))
        count, issues = checkpatch(tree, mbox)
        bad = bool(lk) or count["ERROR"] > 0
        failed |= bad
        report.append({"patch": mbox.name, "leaks": lk, "checkpatch": count, "issues": issues, "pass": not bad})
        print(f"{'ok  ' if not bad else 'FAIL'} {mbox.name}: {len(lk)} leaks, checkpatch "
              f"{count['ERROR']}/{count['WARNING']}/{count['CHECK']} (errors/warnings/checks)")
    (out / "report.json").write_text(json.dumps(report, indent=1) + "\n")
    return 1 if failed else 0


def base_tree(out, view, base_git, base_ref):
    tree = out / "tree"
    if base_git:
        git(base_git, "worktree", "add", "--detach", str(tree), base_ref)
        label = f"{base_ref} ({git(tree, 'rev-parse', 'HEAD').stdout.decode().strip()[:12]})"
    else:
        pin = view.json(kt.pin_rel(view))
        tree.mkdir()
        kt.extract_archive(kt.checked_archive(pin), tree)
        git(tree, "init", "-q")
        git(tree, "add", "-A")
        git(tree, "-c", "user.name=base", "-c", "user.email=base@localhost", "commit", "-q", "-m",
            f"Linux {pin['version']}")
        label = f"Linux {pin['version']} (the pinned archive)"
    return tree, label


def seed_preimages(tree, view, patches):
    """The pinned archive's copies of the files the patches change, written into TREE's object store, so a patch
    made against the pin merges three ways onto another base. Each must be the blob the patch names as its
    preimage; a file the archive does not have (a new file) needs none."""
    want = {}
    for patch in patches:
        for name, (header, _h) in split_diff(patch).items():
            m = re.search(r"(?m)^index ([0-9a-f]{40})\.\.", header)
            if m and set(m.group(1)) != {"0"}:
                want[name] = m.group(1)
    if not want:
        return 0
    pin = view.json(kt.pin_rel(view))
    tmp = tree.parent / "pin-preimages"
    tmp.mkdir()
    try:
        run(["tar", "-xJf", str(kt.checked_archive(pin)), "--strip-components=1", "-C", str(tmp), "--wildcards",
             *[f"*/{n}" for n in want]])
        for name, blob in want.items():
            got = git(tree, "hash-object", "-w", str(tmp / name)).stdout.decode().strip()
            if got != blob:
                raise SystemExit(f"{name}: the pinned archive's blob is {got[:12]}, the patch's preimage {blob[:12]}")
    finally:
        shutil.rmtree(tmp)
    return len(want)


def cmd_build(args):
    view = kt.RepoView()
    out = Path(args.out).resolve()
    tree, obj = out / "tree", out / "build"
    start = (out / "start").read_text().strip()
    head = git(tree, "rev-parse", "HEAD").stdout.decode().strip()
    commits = [start] + git(tree, "rev-list", "--reverse", f"{start}..{head}").stdout.decode().split()
    ident = view.json(f"kernel/identities/{args.identity}.json")
    cfg = view.read(ident["config"])
    pin = view.json(kt.pin_rel(view))
    env = dict(kt.os.environ)
    env["PATH"] = str(kt.paths.expand(pin["toolchain_bin"])) + kt.os.pathsep + env["PATH"]
    make = ["make", "-C", str(tree), f"O={obj}", "ARCH=arm", f"CROSS_COMPILE={pin['cross_compile']}", "PAHOLE="]
    if args.w1:
        make.append("W=1")
    obj.mkdir(exist_ok=True)
    results, failed = [], False
    try:
        for n, c in enumerate(commits):
            git(tree, "checkout", "-q", "--detach", c)
            (obj / ".config").write_bytes(cfg)
            log = out / f"build-{n:02d}.log"
            with open(log, "wb") as fh:
                r = subprocess.run(make + ["olddefconfig"], env=env, stdout=fh, stderr=subprocess.STDOUT)
                if not r.returncode:
                    target = kt.image_target(obj / ".config")
                    r = subprocess.run(make + [f"-j{args.jobs}", target], env=env, stdout=fh, stderr=subprocess.STDOUT)
            text = log.read_text(errors="replace")
            warnings = sorted({ln.strip() for ln in text.splitlines() if ": warning: " in ln})
            subject = git(tree, "log", "-1", "--format=%s", c).stdout.decode().strip()
            results.append({"prefix": n, "commit": c[:12], "subject": subject, "exit": r.returncode,
                            "warnings": warnings, "log": log.name})
            failed |= r.returncode != 0
            print(f"{'ok  ' if not r.returncode else 'FAIL'} {n:02d} {c[:12]} {subject[:60]}: "
                  f"exit {r.returncode}, {len(warnings)} warnings")
    finally:
        git(tree, "checkout", "-q", "--detach", head)
    (out / "builds.json").write_text(json.dumps(results, indent=1) + "\n")
    return 1 if failed else 0


def cmd_export(args):
    view = kt.RepoView()
    plan_path = Path(args.plan)
    plan = json.loads(plan_path.read_text())
    pre, pats = plan_changes(view, plan)
    messages = []
    for e, _p, _f in pats:
        msg = (plan_path.parent / e["message"]).read_text()
        if not msg.strip() or "\n\n" not in msg.strip() + "\n\n":
            raise SystemExit(f"{e['message']}: want a subject line, a blank line and a body")
        messages.append(msg.rstrip() + "\n")
    out = Path(args.out).resolve()
    if out.exists():
        raise SystemExit(f"refusing: {out} exists")
    if out.is_relative_to(REPO):
        raise SystemExit(f"refusing: {out} is inside the repository")
    out.mkdir(parents=True)
    tree, label = base_tree(out, view, args.base_git, args.base_ref)
    name, email = re.fullmatch(r"(.+?) <(.+)>", plan["from"]).groups()
    ident = ["-c", f"user.name={name}", "-c", f"user.email={email}"]
    three_way = bool(args.base_git)
    if three_way:
        seed_preimages(tree, view, [p for _e, p, _f in pre + pats])
    merged = []
    for e, patch, files in pre:
        merged += [f"prerequisite {e.get('what', e['layer'])}: {f}" for f in apply_change(tree, patch, files, three_way)]
    if pre:
        git(tree, *ident, "commit", "-q", "-m", "prerequisites, sent ahead (not exported)")
    start = git(tree, "rev-parse", "HEAD").stdout.decode().strip()
    (out / "start").write_text(start + "\n")
    for (e, patch, files), msg in zip(pats, messages):
        merged += [f"{msg.splitlines()[0]}: {f}" for f in apply_change(tree, patch, files, three_way)]
        git(tree, *ident, "commit", "-q", "-F", "-", data=msg.encode())
    pdir = out / "patches"
    git(tree, "format-patch", "-q", "-o", str(pdir), f"--subject-prefix={plan.get('subject_prefix', 'PATCH')}",
        "--cover-letter", f"{start}..HEAD")
    for cover in pdir.glob("0000-*.patch"):
        cover.rename(cover.with_suffix(".cover"))
    print(f"{len(pats)} patches on {label}, {len(pre)} prerequisites: {pdir}")
    for m in merged:
        print(f"  merged, both sides added at one place (base's lines first): {m}")
    (out / "merged.json").write_text(json.dumps(merged, indent=1) + "\n")
    return check(out)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("export")
    p.add_argument("plan")
    p.add_argument("out")
    p.add_argument("--base-git")
    p.add_argument("--base-ref")
    p = sub.add_parser("check")
    p.add_argument("out")
    p = sub.add_parser("build")
    p.add_argument("out")
    p.add_argument("identity")
    p.add_argument("--jobs", type=int, default=8)
    p.add_argument("--w1", action="store_true")
    args = ap.parse_args()
    if args.cmd == "export":
        if bool(args.base_git) != bool(args.base_ref):
            ap.error("--base-git and --base-ref go together")
        return cmd_export(args)
    if args.cmd == "build":
        return cmd_build(args)
    return check(Path(args.out).resolve())


if __name__ == "__main__":
    sys.exit(main())
