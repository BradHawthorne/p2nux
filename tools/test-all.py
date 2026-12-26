#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""Every host test suite the repository has, run in turn and reported one line a suite. Nothing touches the board.

A suite is its directory's own entry point (tools/tests by unittest discovery). A suite whose needs this host does
not meet - a POSIX host, a host gcc, the cross toolchain - is SKIP with the reason, never a pass.

    python3 tools/test-all.py                  # every suite this host can run
    python3 tools/test-all.py --list           # the suites and what each needs
    python3 tools/test-all.py tools -v

A suite that passes reports its tests and how many of them skipped, with each skip's reason: a test that skips
(a datasheet not downloaded, no freestanding cross compiler) proves nothing, and a pass must not hide it.

Exit status 1 when any suite fails, 2 when a name given selects no suite. A Python test is test_<unit>.py, importable and found by unittest discovery
(tools/tests/test_<unit>.py for a tool, <directory>/tests/test_<unit>.py for a userspace directory).
"""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))   # tools/, so `python3 -I` finds bench too
from bench import paths  # noqa: E402

REPO = Path(__file__).resolve().parents[1]
PY = sys.executable


def py(*args):
    return [PY, "-B", *args]


# name, command (run from the repository's root), what the host needs
SUITES = [
    ("tools", py("-m", "unittest", "discover", "-s", "tools/tests"), ()),
    ("userspace/libc", py("-m", "unittest", "discover", "-s", "userspace/libc/tests"), ("posix", "gcc")),
    ("userspace/fdpic", py("-m", "unittest", "discover", "-s", "userspace/fdpic/tests"), ("posix", "cross")),
    ("userspace/fruitjam", py("-m", "unittest", "discover", "-s", "userspace/fruitjam/tests"), ("posix", "gcc")),
    ("userspace/shell-apps", py("-m", "unittest", "discover", "-s", "userspace/shell-apps/tests"), ("posix", "gcc")),
    ("firmware/c6-nic", py("firmware/c6-nic/tests/run.py"), ("posix", "gcc")),
]


def unmet(needs):
    """Why this host cannot run a suite that needs these, or None."""
    for need in needs:
        if need == "posix" and os.name != "posix":
            return "needs a POSIX host"
        if need == "gcc" and not shutil.which("gcc"):
            return "needs a host gcc"
        if need == "cross" and not shutil.which(paths.cross_prefix() + "gcc"):
            return f"needs the cross toolchain ({paths.cross_prefix()}gcc)"
    return None


def unittest_suite(command):
    """whether a suite's command runs Python tests that unittest may count"""
    return len(command) > 4 and command[0] == PY and command[2] == "-m" and command[3:5] == ["unittest", "discover"]


def read_counts(path):
    """the summary tools/unittest-counts.py wrote, or None when the suite did not run under unittest"""
    try:
        data = json.loads(Path(path).read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None
    return data if data.get("unittest") else None


def run_suite(name, command, verbose=False):
    """(PASS or FAIL, seconds, the output's tail, what unittest counted it ran and skipped)

    A unittest suite runs under tools/unittest-counts.py, which records what unittest.TestResult counted: tests run,
    failures, errors and every skip, whatever the printed output looks like (a skip whose reason is printed on the
    next line, after a docstring, was missed by reading the output)."""
    command = [*command, "-v"] if command[-3:-1] == ["discover", "-s"] else list(command)
    summary = None
    if unittest_suite(command):
        fd, summary = tempfile.mkstemp(prefix="test-all-", suffix=".json")
        os.close(fd)
        os.unlink(summary)
        command = [command[0], command[1], str(REPO / "tools" / "unittest-counts.py"), summary, *command[2:]]
    t0 = time.monotonic()
    try:
        r = subprocess.run(command, cwd=REPO, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                           errors="replace")
        data = read_counts(summary) if summary else None
    finally:
        if summary and os.path.exists(summary):
            os.unlink(summary)
    out = r.stdout or ""
    if verbose:
        print(out, end="", flush=True)
    tail = "" if verbose else "\n".join(out.splitlines()[-40:])
    counts = f"{data['ran']} tests, {len(data['skipped'])} skipped" if data else ""
    reasons = [f"{test}: {why}" for test, why in (data or {}).get("skipped", [])]
    return ("PASS" if r.returncode == 0 else "FAIL"), round(time.monotonic() - t0, 1), tail, (counts, reasons)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("suites", nargs="*", help="run only these (by name, or a name's leading part)")
    ap.add_argument("--list", action="store_true", help="the suites and what each needs; run nothing")
    ap.add_argument("-v", "--verbose", action="store_true", help="each suite's own output as it runs")
    args = ap.parse_args(argv)
    match = lambda name, w: name == w or name.startswith(w.rstrip("/") + "/")
    unknown = [w for w in args.suites if not any(match(s[0], w) for s in SUITES)]
    if unknown:   # a selection that runs nothing must not pass
        print(f"no suite named {', '.join(unknown)}; the suites are {', '.join(s[0] for s in SUITES)}",
              file=sys.stderr)
        return 2
    chosen = [s for s in SUITES if not args.suites or any(match(s[0], w) for w in args.suites)]
    if args.list:
        for name, command, needs in chosen:
            print(f"{name:46s} {', '.join(needs) or '-':38s} {unmet(needs) or 'runs here'}")
        return 0
    results = []
    for name, command, needs in chosen:
        why = unmet(needs)
        if why:
            results.append((name, "SKIP", 0.0, why, 0))
            print(f"SKIP {name}: {why}", flush=True)
            continue
        print(f".... {name}", flush=True)
        verdict, seconds, tail, (counts, reasons) = run_suite(name, command, args.verbose)
        results.append((name, verdict, seconds, counts, len(reasons)))
        print(f"{verdict} {name} ({seconds} s{', ' + counts if counts else ''})", flush=True)
        for why in reasons:
            print(f"     skipped: {why}", flush=True)
        if verdict == "FAIL" and tail:
            print("     " + tail.replace("\n", "\n     "), flush=True)
    print()
    for name, verdict, seconds, why, _n in results:
        print(f"{verdict:4s} {name:46s} {seconds:7.1f} s  {why}")
    failed = [r for r in results if r[1] == "FAIL"]
    print(f"{sum(r[1] == 'PASS' for r in results)} suites passed, {len(failed)} failed, "
          f"{sum(r[1] == 'SKIP' for r in results)} skipped; {sum(r[4] for r in results)} tests skipped inside them")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
