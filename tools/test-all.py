#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Bradley Hawthorne
"""Every host test suite the repository has, run in turn and reported one line a suite. Nothing touches the board.

A suite is its directory's own entry point (tools/tests by unittest discovery). A suite whose needs this host does
not meet - a POSIX host, a host gcc, the cross toolchain - is SKIP with the reason, never a pass.

    python3 tools/test-all.py                  # every suite this host can run
    python3 tools/test-all.py --list           # the suites and what each needs
    python3 tools/test-all.py tools -v

Exit status 1 when any suite fails. A Python test is test_<unit>.py, importable and found by unittest discovery
(tools/tests/test_<unit>.py for a tool).
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time

from bench import paths

REPO = Path(__file__).resolve().parents[1]
PY = sys.executable


def py(*args):
    return [PY, "-B", *args]


# name, command (run from the repository's root), what the host needs
SUITES = [
    ("tools", py("-m", "unittest", "discover", "-s", "tools/tests"), ()),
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


def run_suite(name, command, verbose=False):
    """(PASS or FAIL, seconds, the output's tail)"""
    t0 = time.monotonic()
    r = subprocess.run(command, cwd=REPO, stdout=None if verbose else subprocess.PIPE,
                       stderr=subprocess.STDOUT, text=True, errors="replace")
    tail = "" if verbose else "\n".join((r.stdout or "").splitlines()[-40:])
    return ("PASS" if r.returncode == 0 else "FAIL"), round(time.monotonic() - t0, 1), tail


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("suites", nargs="*", help="run only these (by name, or a name's leading part)")
    ap.add_argument("--list", action="store_true", help="the suites and what each needs; run nothing")
    ap.add_argument("-v", "--verbose", action="store_true", help="each suite's own output as it runs")
    args = ap.parse_args(argv)
    chosen = [s for s in SUITES if not args.suites or any(s[0] == w or s[0].startswith(w.rstrip("/") + "/")
                                                          for w in args.suites)]
    if args.list:
        for name, command, needs in chosen:
            print(f"{name:46s} {', '.join(needs) or '-':38s} {unmet(needs) or 'runs here'}")
        return 0
    results = []
    for name, command, needs in chosen:
        why = unmet(needs)
        if why:
            results.append((name, "SKIP", 0.0, why))
            print(f"SKIP {name}: {why}", flush=True)
            continue
        print(f".... {name}", flush=True)
        verdict, seconds, tail = run_suite(name, command, args.verbose)
        results.append((name, verdict, seconds, ""))
        print(f"{verdict} {name} ({seconds} s)", flush=True)
        if verdict == "FAIL" and tail:
            print("     " + tail.replace("\n", "\n     "), flush=True)
    print()
    for name, verdict, seconds, why in results:
        print(f"{verdict:4s} {name:46s} {seconds:7.1f} s  {why}")
    failed = [r for r in results if r[1] == "FAIL"]
    print(f"{sum(r[1] == 'PASS' for r in results)} passed, {len(failed)} failed, "
          f"{sum(r[1] == 'SKIP' for r in results)} skipped")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
