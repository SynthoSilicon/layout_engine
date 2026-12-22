#!/usr/bin/env python3
"""
Summarizes the `coverage` target's lcov.info as Markdown: line and branch
coverage per source module, hand-written and generated code apart, and the
hand-written files with the most lines no test runs. Tests, benchmarks,
examples and system headers are left out, so report.txt's own total (which
counts them) differs.

    python3 scripts/coverage_summary.py <source dir> <build dir>
"""

import sys
from collections import defaultdict
from pathlib import Path
from typing import Dict, List, Optional, Tuple

SKIP_PARTS = {"tests", "benchmarks", "test_support"}
WORST_FILES = 15


class Counts:
    """Lines and branches found, and how many of each ran."""

    def __init__(self) -> None:
        self.lines = self.lines_hit = self.branches = self.branches_hit = 0

    def add(self, other: "Counts") -> None:
        self.lines += other.lines
        self.lines_hit += other.lines_hit
        self.branches += other.branches
        self.branches_hit += other.branches_hit


def parse_lcov(text: str) -> Dict[str, Counts]:
    """Each file's totals, from lcov's LF/LH/BRF/BRH records."""
    fields = {"LF": "lines", "LH": "lines_hit", "BRF": "branches", "BRH": "branches_hit"}
    files: Dict[str, Counts] = {}
    current = Counts()
    for line in text.splitlines():
        tag, _, value = line.partition(":")
        if tag == "SF":
            current = files.setdefault(value, Counts())
        elif tag in fields:
            setattr(current, fields[tag], getattr(current, fields[tag]) + int(value))
    return files


def classify(path: str, source: Path, build: Path) -> Optional[Tuple[str, str]]:
    """(kind, module) of a covered file, or None for one left out. The build
    tree is checked first: it can be inside the source tree."""
    file = Path(path)
    for kind, root in (("Generated", build / "generated"), ("Hand-written", source / "src")):
        if file.is_relative_to(root):
            parts = file.relative_to(root).parts
            if len(parts) < 2 or SKIP_PARTS & set(parts) or "_test" in file.stem:
                return None
            return kind, parts[0]
    return None


def percent(hit: int, found: int) -> str:
    return f"{100 * hit / found:.1f}%" if found else "-"


def row(name: str, c: Counts) -> str:
    return f"| {name} | {percent(c.lines_hit, c.lines)} | {c.lines} | {percent(c.branches_hit, c.branches)} | {c.branches} |"


def summarize(lcov: str, source: Path, build: Path, failed_tests: str = "") -> str:
    modules: Dict[str, Dict[str, Counts]] = defaultdict(lambda: defaultdict(Counts))
    hand_written: List[Tuple[str, Counts]] = []
    for path, counts in parse_lcov(lcov).items():
        where = classify(path, source, build)
        if where is None:
            continue
        kind, module = where
        modules[kind][module].add(counts)
        if kind == "Hand-written":
            hand_written.append((str(Path(path).relative_to(source)), counts))
    if not hand_written:
        raise ValueError(f"no file under {source / 'src'} in the coverage data")

    out = ["## Test coverage", ""]
    if failed_tests.strip():
        out += ["**Some tests failed, so these numbers may be low:**", "", "```", failed_tests.strip(), "```", ""]
    for kind in ("Hand-written", "Generated"):
        if not modules[kind]:
            continue
        total = Counts()
        for counts in modules[kind].values():
            total.add(counts)
        out += [f"### {kind} code", "", "| Module | Lines run | Lines | Branches taken | Branches |", "|---|--:|--:|--:|--:|"]
        out += [row(name, modules[kind][name]) for name in sorted(modules[kind])]
        out += [row("**Total**", total), ""]
    hand_written.sort(key=lambda item: (item[1].lines_hit - item[1].lines, item[0]))
    out += ["### Hand-written files with the most untested lines", "", "| File | Lines not run | Lines run |", "|---|--:|--:|"]
    out += [f"| `{name}` | {c.lines - c.lines_hit} | {percent(c.lines_hit, c.lines)} |"
            for name, c in hand_written[:WORST_FILES] if c.lines > c.lines_hit]
    return "\n".join(out) + "\n"


def main(argv: List[str]) -> int:
    if len(argv) != 3:
        print("usage: coverage_summary.py <source dir> <build dir>", file=sys.stderr)
        return 2
    source, build = Path(argv[1]).resolve(), Path(argv[2]).resolve()
    failed = build / "coverage" / "failed_tests.txt"
    print(summarize((build / "coverage" / "lcov.info").read_text(), source, build,
                    failed.read_text() if failed.exists() else ""), end="")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
