"""cmake/generate_le_shell_version.cmake: the version le_shell's banner shows."""

import os
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[2] / "cmake" / "generate_le_shell_version.cmake"


def git(directory, *args):
    identity = ["-c", "user.name=t", "-c", "user.email=t@example.com", "-c", "commit.gpgsign=false", "-c", "tag.gpgsign=false"]
    return subprocess.run(["git", *identity, *args], cwd=directory, check=True, capture_output=True, text=True).stdout.strip()


def commit(directory, message):
    git(directory, "commit", "-q", "--allow-empty", "-m", message)
    return git(directory, "rev-parse", "--short", "HEAD")


class TestLeShellVersion(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.project = self.root / "project"
        self.project.mkdir()
        git(self.project, "init", "-q")
        self.project_commit = commit(self.project, "project")

    def version(self, source):
        header = self.root / "version.hpp"
        cmake = os.environ.get("CMAKE_COMMAND", "cmake")
        # A temp directory under a repository would be found by git too.
        env = {**os.environ, "GIT_CEILING_DIRECTORIES": str(self.root)}
        args = [f"-DSOURCE_DIR={source}", "-DPROJECT_VERSION=1.2.3", f"-DOUTPUT_FILE={header}", "-P", str(SCRIPT)]
        subprocess.run([cmake, *args], check=True, capture_output=True, env=env)
        return re.search(r'LE_SHELL_VERSION "(.*)"', header.read_text())[1]

    def test_a_checkout_shows_its_commit_and_its_version_when_tagged(self):
        self.assertEqual(self.version(self.project), self.project_commit)
        git(self.project, "tag", "v1.2.3")
        self.assertEqual(self.version(self.project), "1.2.3")

    def test_a_checkout_reached_through_a_link_shows_its_commit(self):
        link = self.root / "link"
        link.symlink_to(self.project)
        self.assertEqual(self.version(link), self.project_commit)

    def test_a_worktree_shows_its_own_commit(self):
        git(self.project, "worktree", "add", "-q", "-b", "other", "tree")
        own = commit(self.project / "tree", "other")
        self.assertNotEqual(own, self.project_commit)
        self.assertEqual(self.version(self.project / "tree"), own)

    def test_an_exported_tree_inside_a_project_shows_the_commit_it_came_from(self):
        source = self.project / ".le" / "src" / "layout_engine"
        source.mkdir(parents=True)
        (source / ".le_rev").write_text("843624f0123456789abcdef0123456789abcdef0\n")
        self.assertEqual(self.version(source), "843624f")
        git(self.project, "tag", "v9")  # the project's tag isn't Layout Engine's
        self.assertEqual(self.version(source), "843624f")

    def test_a_copy_that_names_no_commit_is_unknown(self):
        source = self.project / "vendored"
        source.mkdir()
        self.assertEqual(self.version(source), "unknown")
        self.assertEqual(self.version(self.root), "unknown")


if __name__ == "__main__":
    unittest.main()
