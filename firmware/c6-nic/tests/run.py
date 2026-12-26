#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (C) 2026 Brad Hawthorne
"""c6-nic's host tests: the register map and the frame header (main/nic_core.c), under sanitizers, then plain at -O2.

    python3 firmware/c6-nic/tests/run.py
"""
from pathlib import Path
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
MAIN = HERE.parent / "main"
BASE = ["gcc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I" + str(MAIN)]
BUILDS = [("asan", ["-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer"]), ("plain", ["-O2"])]

with tempfile.TemporaryDirectory(prefix="c6-nic-") as temp:
    for build, flags in BUILDS:
        binary = str(Path(temp) / f"nic-tests-{build}")
        subprocess.run(BASE + flags + [str(HERE / "test_nic_core.c"), str(MAIN / "nic_core.c"), "-o", binary],
                       check=True, timeout=60)
        print(f"[nic {build}]", flush=True)
        subprocess.run([binary], check=True, timeout=60)
