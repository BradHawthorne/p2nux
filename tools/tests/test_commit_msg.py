# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Bradley Hawthorne
"""tools/git-hooks/commit-msg: the effective author's sign-off, in the trailer block; Assisted-by names a model."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

HOOK = Path(__file__).resolve().parents[1] / "git-hooks" / "commit-msg"
ME = "Some Person <person@example.invalid>"
SOB = "Signed-off-by: " + ME


class Hook(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="commit-msg-")
        self.addCleanup(tmp.cleanup)
        self.repo = Path(tmp.name)
        subprocess.run(["git", "init", "-q", str(self.repo)], check=True)
        for k, v in (("user.name", "Some Person"), ("user.email", "person@example.invalid")):
            subprocess.run(["git", "-C", str(self.repo), "config", k, v], check=True)

    def hook(self, body, **env):
        msg = self.repo / "MSG"
        msg.write_text(body)
        clean = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
        return subprocess.run(["sh", str(HOOK), str(msg)], cwd=self.repo, env=dict(clean, **env),
                              capture_output=True).returncode

    def test_the_authors_sign_off_passes(self):
        self.assertEqual(self.hook(f"x\n\n{SOB}\n"), 0)
        self.assertEqual(self.hook(f"x\n\nAssisted-by: Claude:claude-opus-5-5\n{SOB}\n"), 0)

    def test_no_sign_off_fails(self):
        self.assertEqual(self.hook("x\n\nAssisted-by: Claude:claude-opus-5-5\n"), 1)

    def test_someone_elses_sign_off_fails(self):
        self.assertEqual(self.hook("x\n\nSigned-off-by: Other <o@example.invalid>\n"), 1)

    def test_the_effective_author_counts_not_the_configured_one(self):
        other = {"GIT_AUTHOR_NAME": "Actual Author", "GIT_AUTHOR_EMAIL": "actual@example.invalid"}
        self.assertEqual(self.hook(f"x\n\n{SOB}\n", **other), 1)
        self.assertEqual(self.hook("x\n\nSigned-off-by: Actual Author <actual@example.invalid>\n", **other), 0)

    def test_a_sign_off_outside_the_trailer_block_does_not_count(self):
        self.assertEqual(self.hook(f"x\n\n{SOB}\n\nmore text after it\n"), 1)

    def test_assisted_by_names_agent_and_model(self):
        for bad in ("Assisted-by: Claude", "Assisted-by: :", "Assisted-by: Claude:", "Assisted-by: :model"):
            self.assertEqual(self.hook(f"x\n\n{bad}\n{SOB}\n"), 1, bad)

    def test_the_clone_identity_holds(self):
        subprocess.run(["git", "-C", str(self.repo), "config", "p2nux.identity", "Other <o@example.invalid>"],
                       check=True)
        self.assertEqual(self.hook(f"x\n\n{SOB}\n"), 1)


if __name__ == "__main__":
    unittest.main()
