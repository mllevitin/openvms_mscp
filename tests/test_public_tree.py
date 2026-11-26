# SPDX-License-Identifier: Apache-2.0
# Created by mlevitin & Codex.

"""Tests for public repository checks against the Git index and history."""

import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


AUDIT = Path(__file__).resolve().parents[1] / "tools/check_public_tree.py"


class PublicTreeTests(unittest.TestCase):
    def setUp(self):
        book = tempfile.TemporaryDirectory()
        self.addCleanup(book.cleanup)
        self.repo = Path(book.name)
        self.git("init", "-q", "--initial-branch=main", "--template=")
        (self.repo / "docs").mkdir()

    def git(self, *args):
        return subprocess.check_output(
            ["git", "-c", "user.name=Test Author", "-c",
             "user.email=author@example.org", *args], cwd=self.repo
        ).strip()

    def stage(self, relative, content):
        (self.repo / relative).write_text(content, encoding="utf-8")
        self.git("add", "--", relative)

    def audit(self, mode, stdin=""):
        env = {key: value for key, value in os.environ.items()
               if key not in {"GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE"}}
        return subprocess.run(
            [sys.executable, str(AUDIT), mode], cwd=self.repo, env=env,
            input=stdin, text=True, capture_output=True, check=False
        )

    def test_public_document_passes(self):
        self.stage("docs/example.md", "This example uses 192.0.2.10.\n")
        self.assertEqual(self.audit("staged").returncode, 0)

    def test_private_address_is_checked_in_index(self):
        address = ".".join(("192", "168", "10", "20"))
        self.stage("docs/example.md", f"Host {address}\n")
        (self.repo / "docs/example.md").write_text("Public example.\n")
        result = self.audit("staged")
        self.assertEqual(result.returncode, 1)
        self.assertIn("private IPv4", result.stderr)
        self.assertNotIn(address, result.stderr)

    def test_explicit_password_is_not_reported(self):
        value = "synthetic-test-value"
        self.stage("docs/example.md", f"password{': '}{value}\n")
        result = self.audit("staged")
        self.assertEqual(result.returncode, 1)
        self.assertIn("credential assignment", result.stderr)
        self.assertNotIn(value, result.stderr)

    def test_non_english_research_marker_is_still_blocked(self):
        marker = "\u043b\u0438\u0441\u0442\u0438\u043d\u0433"
        self.stage("docs/example.md", marker + "\n")
        result = self.audit("staged")
        self.assertEqual(result.returncode, 1)
        self.assertIn("private research material", result.stderr)
        self.assertNotIn(marker, result.stderr)

    def test_push_checks_content_removed_from_tip(self):
        address = ".".join(("10", "100", "20", "30"))
        self.stage("docs/example.md", f"Host {address}\n")
        self.git("commit", "-qm", "Add example")
        self.stage("docs/example.md", "Public example.\n")
        self.git("commit", "-qm", "Revise example")
        self.assertEqual(self.audit("staged").returncode, 0)
        oid = self.git("rev-parse", "HEAD").decode("ascii")
        result = self.audit("push", f"refs/heads/main {oid} refs/heads/main {'0' * len(oid)}\n")
        self.assertEqual(result.returncode, 1)
        self.assertIn("private IPv4", result.stderr)


if __name__ == "__main__":
    unittest.main()
