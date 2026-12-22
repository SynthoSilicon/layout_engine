"""Tests for scripts/coverage_summary.py: python3 scripts/tests/test_coverage_summary.py"""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from coverage_summary import summarize  # noqa: E402

SOURCE = Path("/w")
BUILD = Path("/w/build_cov")  # inside the source tree, as a local one is


def record(path: str, lines: int, hit: int, branches: int = 0, taken: int = 0) -> str:
    return f"SF:{path}\nDA:1,1\nBRF:{branches}\nBRH:{taken}\nLF:{lines}\nLH:{hit}\nend_of_record\n"


class CoverageSummary(unittest.TestCase):
    def test_modules_are_totalled_with_generated_code_apart(self) -> None:
        text = summarize(
            record("/w/src/api/api.cpp", 100, 90, 10, 5)
            + record("/w/src/api/input.cpp", 100, 60, 10, 6)
            + record("/w/src/io/def_reader.cpp", 50, 50)
            + record("/w/build_cov/generated/api/edit_ops_0.cpp", 10, 1, 4, 1),
            SOURCE, BUILD)
        self.assertIn("| api | 75.0% | 200 | 55.0% | 20 |", text)
        self.assertIn("| io | 100.0% | 50 | - | 0 |", text)
        self.assertIn("| **Total** | 80.0% | 250 | 55.0% | 20 |", text)
        self.assertIn("| api | 10.0% | 10 | 25.0% | 4 |", text)

    def test_tests_and_other_code_are_left_out(self) -> None:
        text = summarize(
            record("/w/src/io/a.cpp", 10, 5)
            + record("/w/src/io/tests/a_test.cpp", 1000, 1000)
            + record("/w/src/pipelines/benchmarks/b.cpp", 1000, 0)
            + record("/w/src/test_support/scratch_dir.hpp", 1000, 0)
            + record("/w/build_cov/generated/api/edit_ops_generated_test_0.cpp", 1000, 1000)
            + record("/w/examples/extensions/hello_ext/src/hello.cpp", 1000, 0)
            + record("/usr/include/tcl8.6/tcl.h", 1000, 0),
            SOURCE, BUILD)
        self.assertNotIn("1000", text)
        self.assertNotIn("Generated", text)

    def test_the_least_tested_files_come_first_and_full_ones_are_not_listed(self) -> None:
        text = summarize(
            record("/w/src/io/small.cpp", 10, 5) + record("/w/src/io/big.cpp", 1000, 900) + record("/w/src/io/full.cpp", 9, 9),
            SOURCE, BUILD)
        self.assertLess(text.index("| `src/io/big.cpp` | 100 | 90.0% |"), text.index("| `src/io/small.cpp` | 5 | 50.0% |"))
        self.assertNotIn("full.cpp", text)

    def test_failed_tests_are_named(self) -> None:
        lcov = record("/w/src/io/a.cpp", 10, 5)
        self.assertIn("12:Broken.Test", summarize(lcov, SOURCE, BUILD, "12:Broken.Test\n"))
        self.assertNotIn("failed", summarize(lcov, SOURCE, BUILD))

    def test_data_from_another_checkout_is_an_error(self) -> None:
        with self.assertRaises(ValueError):
            summarize(record("/elsewhere/src/io/a.cpp", 10, 5), SOURCE, BUILD)


if __name__ == "__main__":
    unittest.main()
