"""
An extension's instructions for AI coding agents: AGENTS.md, and CLAUDE.md
pointing Claude Code at it. AGENTS.md's SDK guide sits between `le:sdk`
markers that record the Layout Engine version it describes; `le` writes and
rewrites that section, and the rest of the file is the author's.

The guide's sources are examples/templates/AGENTS.md.in and CLAUDE.md.in in a
Layout Engine source tree (templates/ in a release bundle or the frozen `le`),
written for an extension named xyz_ext with prefix Xyz.
"""

import re
from pathlib import Path
from typing import Callable, Optional, Tuple

AGENTS = "AGENTS.md"
CLAUDE = "CLAUDE.md"
SOURCE_SUFFIX = ".in"
# The name and prefix the sources are written with.
PLACEHOLDER_NAME = "xyz_ext"
PLACEHOLDER_PREFIX = "Xyz"
_VERSION_TOKEN = "@LE_VERSION@"
_BEGIN_SOURCE = "<!-- le:sdk begin -->"
_BEGIN = re.compile(r"^<!-- le:sdk (?:(?P<version>\S+) )?begin -->$", re.M)
_END = re.compile(r"^<!-- le:sdk end -->\n?", re.M)

# What refresh() did.
CREATED = "created"
UPDATED = "updated"
CURRENT = "current"
MISSING = "missing"  # no AGENTS.md, and creating one wasn't asked for
UNMARKED = "unmarked"  # AGENTS.md without exactly one intact le:sdk section: left alone


def to_snake_case(name: str) -> str:
    """PascalCase to snake_case, as codegen names a class's functions (AcmeRouter -> acme_router)."""
    return "".join("_" + c.lower() if c.isupper() else c for c in name).lstrip("_")


def _lower_camel(prefix: str) -> str:
    return prefix[0].lower() + prefix[1:]


def renamer(old_name: str, old_prefix: str, name: str, prefix: str) -> Callable[[str], str]:
    """Rewrites identifiers derived from an extension's name and prefix, in one
    pass, so a new name containing the old words isn't rewritten twice: the
    name (demo_ext), the prefix (Demo), its UPPER_SNAKE form (DEMO), its
    lowerCamel form before a capital (demoMarker) and its snake_case form
    (demo)."""
    old_snake = to_snake_case(old_prefix)
    snake = to_snake_case(prefix)
    words = [
        (old_name, name),
        (old_snake.upper(), snake.upper()),
        (old_prefix, prefix),
        (_lower_camel(old_prefix), _lower_camel(prefix)),
        (old_snake, snake),
    ]
    # One group per form, tried in order; the lowerCamel form only before a
    # capital, since for a one-word prefix it's the same text as snake_case.
    pattern = re.compile("|".join(f"(?P<w{i}>{re.escape(old)}{'(?=[A-Z])' if i == 3 else ''})" for i, (old, _) in enumerate(words)))
    return lambda text: pattern.sub(lambda m: words[int(m.lastgroup[1:])][1], text)


def sources_dir(layout_engine: Path) -> Optional[Path]:
    """Where a Layout Engine source tree, release bundle or frozen `le` keeps
    the guide's sources; None for a Layout Engine older than the guide."""
    for candidate in (layout_engine / "examples" / "templates", layout_engine / "templates"):
        if (candidate / (AGENTS + SOURCE_SUFFIX)).is_file():
            return candidate
    return None


def render(sources: Path, name: str, prefix: str, version: str) -> Tuple[str, str]:
    """(AGENTS.md, CLAUDE.md) for extension `name`/`prefix`, its guide for Layout Engine `version`."""
    rename = renamer(PLACEHOLDER_NAME, PLACEHOLDER_PREFIX, name, prefix)
    agents = rename((sources / (AGENTS + SOURCE_SUFFIX)).read_text()).replace(_VERSION_TOKEN, version)
    agents = agents.replace(_BEGIN_SOURCE, f"<!-- le:sdk {version} begin -->")
    return agents, rename((sources / (CLAUDE + SOURCE_SUFFIX)).read_text())


def _section(text: str) -> Optional[Tuple[int, int, Optional[str]]]:
    """(start, end, version) of `text`'s one le:sdk section, or None unless there is exactly one, intact."""
    begins = list(_BEGIN.finditer(text))
    ends = list(_END.finditer(text))
    if len(begins) != 1 or len(ends) != 1 or ends[0].start() < begins[0].end():
        return None
    return begins[0].start(), ends[0].end(), begins[0].group("version")


def section_version(directory: Path) -> Optional[str]:
    """The Layout Engine version `directory`'s AGENTS.md guide describes, if it has one."""
    path = directory / AGENTS
    found = _section(path.read_text()) if path.is_file() else None
    return found[2] if found else None


def refresh(directory: Path, sources: Path, name: str, prefix: str, version: str, create: bool) -> str:
    """
    Brings the SDK section of `directory`'s AGENTS.md to Layout Engine
    `version`'s guide, leaving the rest of the file alone. With `create`, a
    missing AGENTS.md is written whole, and a missing CLAUDE.md too.
    """
    agents_text, claude_text = render(sources, name, prefix, version)
    agents = directory / AGENTS
    if not agents.exists():
        if not create:
            return MISSING
        agents.write_text(agents_text)
        if not (directory / CLAUDE).exists():
            (directory / CLAUDE).write_text(claude_text)
        return CREATED
    if create and not (directory / CLAUDE).exists():
        (directory / CLAUDE).write_text(claude_text)
    text = agents.read_text()
    existing = _section(text)
    if existing is None:
        return UNMARKED
    start, end, _ = existing
    new_start, new_end, _ = _section(agents_text)
    updated = text[:start] + agents_text[new_start:new_end] + text[end:]
    if updated == text:
        return CURRENT
    agents.write_text(updated)
    return UPDATED
