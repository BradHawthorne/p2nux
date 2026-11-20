# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""What the tools share. A tool run as `python3 tools/<tool>.py` has tools/ first on sys.path, so `import bench`
finds this package; under `python3 -I` it has not, so each tool puts tools/ first itself before the import.

    paths    the build workspace and the cross toolchain
"""
import importlib.util
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1]
REPO = TOOLS.parent


def load_tool(name, path):
    """A tool file loaded as a module (a dashed command name cannot be imported): its functions, not its main()."""
    path = Path(path)
    spec = importlib.util.spec_from_file_location(name, path if path.is_absolute() else TOOLS / path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module
