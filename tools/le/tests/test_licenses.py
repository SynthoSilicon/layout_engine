"""--license of `le init` and `le new-extension`."""

import contextlib
import datetime
import io
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from le import cli, licenses

YEAR = str(datetime.date.today().year)


class TestLicenses(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        patcher = mock.patch.object(licenses, "git_user_name", lambda: "Git User")
        patcher.start()
        self.addCleanup(patcher.stop)

    def le(self, *args) -> tuple:
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = cli.main(list(args))
        return code, out.getvalue(), err.getvalue()

    def new_extension(self, *args) -> tuple:
        return self.le("new-extension", "acme", "--template", "tcl", "--directory", str(self.root / "acme"), *args)

    def test_nothing_is_written_without_the_option(self):
        code, out, _ = self.new_extension()
        self.assertEqual(code, 0)
        self.assertIn("no license", out)
        self.assertEqual(self.le("init", str(self.root / "chip"))[0], 0)
        self.assertEqual([p for p in self.root.rglob("*") if p.name in ("LICENSE", "NOTICE")], [])

    def test_each_license_names_its_holder_and_year(self):
        for name in licenses.LICENSES:
            directory = self.root / name
            code, out, err = self.le("new-extension", "acme", "--directory", str(directory), "--license", name, "--copyright", "Acme {year} Ltd")
            self.assertEqual(code, 0, err)
            self.assertNotIn("no license", out)
            notice = directory / "NOTICE"
            self.assertEqual(notice.exists(), name == "apache-2.0")
            text = (notice if notice.exists() else directory / "LICENSE").read_text()
            self.assertRegex(text, rf"Copyright (\(c\) )?{YEAR},? Acme \{{year\}} Ltd")
            self.assertNotIn("{holder}", text)

    def test_apache_is_layout_engines_own_text(self):
        self.assertEqual(self.new_extension("--license", "apache-2.0")[0], 0)
        self.assertEqual((self.root / "acme" / "LICENSE").read_text(), (Path(__file__).resolve().parents[3] / "LICENSE").read_text())

    def test_the_holder_defaults_to_gits_user_and_must_exist(self):
        self.assertEqual(self.le("init", str(self.root / "chip"), "--license", "mit")[0], 0)
        self.assertIn(f"Copyright (c) {YEAR} Git User\n", (self.root / "chip" / "LICENSE").read_text())
        with mock.patch.object(licenses, "git_user_name", lambda: ""):
            code, _, err = self.new_extension("--license", "mit")
        self.assertEqual(code, 1)
        self.assertIn("--copyright", err)
        self.assertFalse((self.root / "acme").exists(), "refused before anything is written")

    def test_copyright_needs_a_license(self):
        code, _, err = self.new_extension("--copyright", "Acme")
        self.assertEqual(code, 1)
        self.assertIn("needs --license", err)

    def test_init_never_replaces_a_license(self):
        (self.root / "NOTICE").write_text("mine\n")
        code, _, err = self.le("init", str(self.root), "--license", "apache-2.0")
        self.assertEqual(code, 1)
        self.assertIn("already exists", err)
        self.assertEqual([p.name for p in self.root.iterdir()], ["NOTICE"])
        self.assertEqual((self.root / "NOTICE").read_text(), "mine\n")


if __name__ == "__main__":
    unittest.main()
