"""
`--license` of `le init` and `le new-extension`: writes the LICENSE the author
names (and Apache-2.0's NOTICE, which holds its copyright line). `le` never
picks one: without the flag nothing is written.
"""

import datetime
import subprocess
from pathlib import Path
from typing import Dict, Optional

from le import authoring

# What `--license` offers: each a text in examples/templates/licenses/.
LICENSES = ("apache-2.0", "mit", "bsd-3-clause", "proprietary")


class LicenseError(Exception):
    pass


def git_user_name() -> str:
    """git's configured user.name, or "" without one (or without git)."""
    try:
        return subprocess.run(["git", "config", "user.name"], capture_output=True, text=True).stdout.strip()
    except OSError:
        return ""


def files(license_name: Optional[str], holder: Optional[str], subject: str) -> Dict[str, str]:
    """The license files, by name, for `subject` (the project's or extension's
    name); none without a license. `holder` defaults to git's user.name."""
    if license_name is None:
        if holder is not None:
            raise LicenseError("--copyright needs --license")
        return {}
    if license_name not in LICENSES:
        raise LicenseError(f"no license {license_name!r} (there are {', '.join(LICENSES)})")
    holder = (holder if holder is not None else git_user_name()).strip()
    if not holder:
        raise LicenseError('no copyright holder - pass --copyright "NAME" (git has no user.name to take it from)')
    year = str(datetime.date.today().year)
    text = (authoring.template_dir("licenses") / f"{license_name}.txt").read_text()
    if license_name == "apache-2.0":  # its text is used verbatim, so the copyright line goes in NOTICE
        return {"LICENSE": text, "NOTICE": f"{subject}\nCopyright {year} {holder}\n\n"
                                           "Licensed under the Apache License, Version 2.0 (see LICENSE).\n"}
    return {"LICENSE": text.replace("{year}", year).replace("{holder}", holder)}


def write(directory: Path, texts: Dict[str, str]) -> None:
    for name, text in texts.items():
        (directory / name).write_text(text)


def check_absent(directory: Path, texts: Dict[str, str]) -> None:
    """Raises LicenseError if writing `texts` would replace a file."""
    for name in texts:
        if (directory / name).exists():
            raise LicenseError(f"{directory / name} already exists")
