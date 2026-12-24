"""Compiles generated headers and sources, when a C++23 compiler is available."""

import os
import shutil
import subprocess
from pathlib import Path
from typing import Optional


def compiler() -> Optional[str]:
    """$CXX (ctest sets it to the build's compiler), else c++ on PATH."""
    return os.environ.get("CXX") or shutil.which("c++")


def compile_headers(directory: str) -> subprocess.CompletedProcess:
    """Syntax-checks one translation unit including every header in
    `directory`, then every source of Root's members (the other sources
    include headers from src/)."""
    files = sorted(p.name for p in Path(directory).glob("*.hpp")) + sorted(p.name for p in Path(directory).glob("root*.cpp"))
    source = "".join(f'#include "{name}"\n' for name in files)
    return subprocess.run(
        [compiler(), "-std=c++23", "-fsyntax-only", "-x", "c++", "-I", directory, "-"],
        input=source,
        capture_output=True,
        text=True,
    )
