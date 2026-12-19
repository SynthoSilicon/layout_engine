"""Exporting a pinned commit's tree into .le/src."""

import os
import tempfile
import time
import unittest
from pathlib import Path
from unittest import mock

from le import sources
from tests import helpers


class TestExport(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.repo = self.root / "repo"
        self.repo.mkdir()
        helpers.run("git", "init", "-q", cwd=self.repo)

    def commit(self, files: dict, date: str) -> str:
        for name, text in files.items():
            (self.repo / name).write_text(text)
        with mock.patch.dict(os.environ, {"GIT_AUTHOR_DATE": date, "GIT_COMMITTER_DATE": date}):
            helpers.git_commit_all(self.repo, date)
        return sources.commit_of(self.repo, "HEAD")

    def test_a_moved_pin_replaces_the_tree_with_files_newer_than_any_earlier_build(self):
        first = self.commit({"a.cpp": "1", "gone.cpp": "x"}, "2001-01-01T00:00:00Z")
        (self.repo / "gone.cpp").unlink()
        second = self.commit({"a.cpp": "2"}, "2001-01-02T00:00:00Z")
        dest = self.root / "src"
        sources.export(self.repo, first, dest)
        (dest / "in_source_output.a").write_text("built")
        built_at = time.time()

        sources.export(self.repo, second, dest)
        self.assertEqual((dest / "a.cpp").read_text(), "2")
        self.assertFalse((dest / "gone.cpp").exists())
        self.assertFalse((dest / "in_source_output.a").exists())
        # A build that ran after the first export must see the second's files as changed.
        self.assertGreaterEqual((dest / "a.cpp").stat().st_mtime, built_at - 2)
        self.assertEqual((dest / ".le_rev").read_text().strip(), second)


if __name__ == "__main__":
    unittest.main()
