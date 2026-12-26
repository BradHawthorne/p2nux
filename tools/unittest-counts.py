#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""Run a unittest suite and record what unittest itself counted: tests run, failures, errors and every skip.

    python tools/unittest-counts.py SUMMARY.json [-m] SUITE [args...]

The suite runs as it would on its own, its output unchanged. The counts come from unittest.TestResult itself
(addSkip, addFailure, addError, addExpectedFailure, addUnexpectedSuccess, and testsRun), not from parsing the
printed output, which misses a skip whose reason is printed on the next line (a test with a docstring). A suite
that is not a unittest suite leaves a summary saying so.
"""
import atexit
import json
import os
import runpy
import sys
import unittest

counts = {"unittest": False, "runs": 0, "ran": 0, "failures": [], "errors": [], "skipped": [],
          "expected_failures": 0, "unexpected_successes": 0}


def _wrap(name, key, record):
    original = getattr(unittest.TestResult, name)

    def wrapper(self, test, *args, **kwargs):
        counts["unittest"] = True
        record(test, *args)
        return original(self, test, *args, **kwargs)
    setattr(unittest.TestResult, name, wrapper)


def _skip(test, reason):
    counts["skipped"].append([test.id(), str(reason)])


def _failure(test, err):
    counts["failures"].append(test.id())


def _error(test, err):
    counts["errors"].append(test.id())


def _expected(test, err):
    counts["expected_failures"] += 1


def _unexpected(test):
    counts["unexpected_successes"] += 1


_start = unittest.TestResult.startTest


def start_test(self, test):
    counts["unittest"] = True
    return _start(self, test)


_stop = unittest.TestResult.stopTestRun
_seen = []


def stop_run(self):
    # testsRun is the result's own count, taken once per run
    if not any(r is self for r in _seen):
        _seen.append(self)
        counts["runs"] += 1
        counts["ran"] += self.testsRun
    return _stop(self)


def write_summary(path):
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(counts, f)
    os.replace(tmp, path)


def main(argv):
    if argv[:1] in (["-h"], ["--help"]):
        print("usage: python tools/unittest-counts.py SUMMARY.json [-m] SUITE [args...]")
        print()
        print(__doc__.strip())
        return 0
    if len(argv) < 2:
        print(__doc__, file=sys.stderr)
        return 2
    summary, args = argv[0], argv[1:]
    unittest.TestResult.startTest = start_test
    unittest.TestResult.stopTestRun = stop_run
    _wrap("addSkip", "skipped", _skip)
    _wrap("addFailure", "failures", _failure)
    _wrap("addError", "errors", _error)
    _wrap("addExpectedFailure", "expected_failures", _expected)
    _wrap("addUnexpectedSuccess", "unexpected_successes", _unexpected)
    atexit.register(write_summary, summary)
    if args[0] == "-m":
        sys.argv = [args[1]] + args[2:]
        sys.path[0] = os.getcwd()   # as python -m does
        runpy.run_module(args[1], run_name="__main__", alter_sys=True)
    else:
        sys.argv = list(args)
        sys.path[0] = os.path.dirname(os.path.abspath(args[0]))
        runpy.run_path(args[0], run_name="__main__")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
