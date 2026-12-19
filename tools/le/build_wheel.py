#!/usr/bin/env python3
"""Builds `le`'s pip wheel from a Layout Engine source tree.

The wheel carries the package `le`, codegen's extension_manifest.py as
`le._codegen`, and the data the PyInstaller binary also bundles (the release
key, examples/templates/, the Layout Engine version) in `le/_data`, where
`le.install` looks when it runs from an installed package. It is written
directly as a zip (PEP 427), so building it needs neither setuptools nor
network access.

Usage: build_wheel.py <source root> <version> <output directory>
"""
import base64
import hashlib
import sys
import zipfile
from pathlib import Path
from typing import Iterator, List, Tuple

DISTRIBUTION = "layout_engine_le"
_SKIPPED = {"__pycache__"}


def _files(directory: Path) -> Iterator[Path]:
    for path in sorted(directory.rglob("*")):
        if path.is_file() and not _SKIPPED.intersection(path.relative_to(directory).parts) and path.suffix != ".pyc":
            yield path


def contents(root: Path, version: str) -> List[Tuple[str, bytes]]:
    """(archive name, bytes) of every file in the wheel but its RECORD."""
    package = root / "tools" / "le" / "le"
    entries = [(f"le/{p.relative_to(package).as_posix()}", p.read_bytes()) for p in _files(package)]
    entries.append(("le/_codegen/__init__.py", b""))
    entries.append(("le/_codegen/extension_manifest.py", (root / "codegen" / "codegen" / "extension_manifest.py").read_bytes()))
    entries.append(("le/_data/keys/allowed_signers", (root / "assets" / "keys" / "allowed_signers").read_bytes()))
    entries.append(("le/_data/le_version.txt", f"{version}\n".encode()))
    templates = root / "examples" / "templates"
    entries += [(f"le/_data/templates/{p.relative_to(templates).as_posix()}", p.read_bytes()) for p in _files(templates)]
    info = f"{DISTRIBUTION}-{version}.dist-info"
    entries.append((f"{info}/METADATA", (
        "Metadata-Version: 2.1\n"
        f"Name: {DISTRIBUTION}\n"
        f"Version: {version}\n"
        "Summary: le, the Layout Engine package manager\n"
        "License: Apache-2.0\n"
        "Requires-Python: >=3.11\n").encode()))
    entries.append((f"{info}/LICENSE", (root / "LICENSE").read_bytes()))
    entries.append((f"{info}/NOTICE", (root / "NOTICE").read_bytes()))
    entries.append((f"{info}/WHEEL", (
        "Wheel-Version: 1.0\n"
        "Generator: layout_engine build_wheel.py\n"
        "Root-Is-Purelib: true\n"
        "Tag: py3-none-any\n").encode()))
    entries.append((f"{info}/entry_points.txt", b"[console_scripts]\nle = le.cli:main\n"))
    return entries


def _record_line(name: str, data: bytes) -> str:
    digest = base64.urlsafe_b64encode(hashlib.sha256(data).digest()).rstrip(b"=").decode()
    return f"{name},sha256={digest},{len(data)}"


def build(root: Path, version: str, out_dir: Path) -> Path:
    """Writes the wheel into `out_dir` and returns its path."""
    entries = contents(root, version)
    record_name = f"{DISTRIBUTION}-{version}.dist-info/RECORD"
    record = "\n".join([_record_line(n, d) for n, d in entries] + [f"{record_name},,", ""]).encode()
    out_dir.mkdir(parents=True, exist_ok=True)
    wheel = out_dir / f"{DISTRIBUTION}-{version}-py3-none-any.whl"
    with zipfile.ZipFile(wheel, "w", zipfile.ZIP_DEFLATED) as z:
        for name, data in entries + [(record_name, record)]:
            info = zipfile.ZipInfo(name, date_time=(1980, 1, 1, 0, 0, 0))  # reproducible
            info.external_attr = 0o644 << 16
            info.compress_type = zipfile.ZIP_DEFLATED
            z.writestr(info, data)
    return wheel


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit(__doc__.strip().splitlines()[-1])
    print(build(Path(sys.argv[1]), sys.argv[2], Path(sys.argv[3])))
