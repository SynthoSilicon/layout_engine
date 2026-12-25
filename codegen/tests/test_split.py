import collections
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from click.testing import CliRunner

from codegen import edit_op_tests, generator, tcl_generator
from codegen.cli import cli
from codegen.split import split_to_size

REPO = Path(__file__).resolve().parents[2]
SCHEMA = str(REPO / "src" / "database" / "schema.py")
NOTES_EXTENSION = str(REPO / "examples" / "extensions" / "hello_ext")


class TestSplitToSize(unittest.TestCase):
    def test_as_many_groups_as_the_size_takes(self):
        self.assertEqual(split_to_size(list("abcd"), [5, 5, 5, 5], 10), [["a", "c"], ["b", "d"]])
        self.assertEqual(len(split_to_size(list("abcd"), [5, 5, 5, 6], 10)), 3)

    def test_never_more_groups_than_items(self):
        self.assertEqual(split_to_size(["big", "small"], [100, 1], 10), [["big"], ["small"]])

    def test_no_items_is_one_empty_group(self):
        self.assertEqual(split_to_size([], [], 10), [[]])


class TestFileCounts(unittest.TestCase):
    def run_cli(self, *args):
        result = CliRunner().invoke(cli, ["--schema", SCHEMA, *args], catch_exceptions=False)
        self.assertEqual(result.exit_code, 0, result.output)
        return result.output

    def counts(self, *args):
        lines = re.findall(r"^(\w+)=(\d+)$", self.run_cli("--target", "filecounts", *args), re.MULTILINE)
        return {stem: int(n) for stem, n in lines}

    def written(self, *args):
        """The numbered files the database and tcl targets write, by stem."""
        found = collections.defaultdict(set)
        with tempfile.TemporaryDirectory() as out:
            self.run_cli("--target", "database", "--no-history", "--output", f"{out}/database", *args)
            self.run_cli("--target", "tcl", "--output", out, *args)
            for path in Path(out).rglob("*.cpp"):
                if match := re.fullmatch(r"(.+)_(\d+)", path.stem):
                    found[match[1]].add(int(match[2]))
        for stem, numbers in found.items():
            self.assertEqual(numbers, set(range(len(numbers))), stem)
        return {stem: len(numbers) for stem, numbers in found.items()}

    def test_the_counts_are_the_files_written(self):
        counts = self.counts()
        self.assertEqual(set(counts), {"root", "native_class_ops", "edit_ops", "search", "edit_ops_generated_test"})
        self.assertEqual(counts, self.written())

    def test_an_extension_with_classes_gets_its_own_test_files(self):
        counts = self.counts("--extension", NOTES_EXTENSION)
        self.assertEqual(counts["edit_ops_generated_hello_ext_test"], 1)
        self.assertEqual(counts, self.written("--extension", NOTES_EXTENSION))

    def test_smaller_files_make_more_of_them(self):
        before = self.counts()
        sources = {stem: (template, size // 2) for stem, (template, size) in tcl_generator.CLASS_SOURCES.items()}
        with (
            mock.patch.object(generator, "ROOT_FILE_SIZE", generator.ROOT_FILE_SIZE // 2),
            mock.patch.object(generator, "NATIVE_CLASS_OPS_FILE_SIZE", generator.NATIVE_CLASS_OPS_FILE_SIZE // 2),
            mock.patch.object(tcl_generator, "CLASS_SOURCES", sources),
            mock.patch.object(edit_op_tests, "FILE_SIZE", edit_op_tests.FILE_SIZE // 2),
        ):
            after = self.counts()
            self.assertEqual(after, self.written())
        for stem, count in before.items():
            self.assertGreater(after[stem], count, stem)

    def run_process(self, schema):
        """As CMake runs it, which reads the counts from stdout and the errors from stderr."""
        command = [sys.executable, "-m", "codegen.cli", "--schema", schema, "--target", "filecounts"]
        return subprocess.run(command, cwd=REPO / "codegen", capture_output=True, text=True)

    def test_stdout_has_only_the_counts(self):
        result = self.run_process(SCHEMA)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertRegex(result.stdout, r"\A(\w+=[1-9]\d*\n)+\Z")

    def test_a_schema_that_cant_generate_fails_with_the_reason_and_no_counts(self):
        result = self.run_process(str(Path(__file__).parent / "schemas" / "validation_failures.py"))
        self.assertEqual(result.returncode, 1)
        self.assertEqual(result.stdout, "")
        self.assertIn("ERROR: ", result.stderr)


if __name__ == "__main__":
    unittest.main()
