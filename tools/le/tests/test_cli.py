"""The top-level `le` command line."""

import contextlib
import io
import unittest

from le import cli, install as installer


class TestVersion(unittest.TestCase):
    def test_version_prints_les_own_version_without_a_subcommand(self):
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err), self.assertRaises(SystemExit) as exit:
            cli.main(["--version"])
        self.assertEqual(exit.exception.code, 0, err.getvalue())
        self.assertEqual(out.getvalue(), f"le {installer.own_layout_engine_version()}\n")

    def test_no_subcommand_is_still_an_error(self):
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as exit:
            cli.main([])
        self.assertEqual(exit.exception.code, 2)


if __name__ == "__main__":
    unittest.main()
