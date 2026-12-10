#!/usr/bin/env python3
"""Checks a placed DEF's standard cells are legal, independently of Layout Engine.

    check_placement.py <cells.lef> <placed.def>

Every CORE cell must be PLACED or FIXED, on a ROW (its y the row's, its x on
the row's site grid, its orientation the row's), and no two may overlap.
Exits 1 and lists the first problems otherwise. Reads only what it needs:
LEF SITE/MACRO sizes and CLASS, DEF UNITS, ROW and COMPONENTS.
"""

import re
import sys


def read_lef(path):
    sites, macros = {}, {}
    kind = name = None
    for line in open(path):
        words = line.split()
        if not words:
            continue
        if words[0] in ("SITE", "MACRO") and len(words) == 2:
            kind, name = words
            (sites if kind == "SITE" else macros)[name] = {"class": "CORE", "size": None}
        elif kind and words[0] == "CLASS":
            (sites if kind == "SITE" else macros)[name]["class"] = words[1].upper()
        elif kind and words[0] == "SIZE":
            (sites if kind == "SITE" else macros)[name]["size"] = (float(words[1]), float(words[3]))
        elif kind and words[0] == "END" and len(words) == 2 and words[1] == name:
            kind = name = None
    return sites, macros


def read_def(path):
    text = open(path).read()
    units = int(re.search(r"UNITS\s+DISTANCE\s+MICRONS\s+(\d+)", text).group(1))
    rows = []
    for m in re.finditer(r"^\s*ROW\s+\S+\s+(\S+)\s+(-?\d+)\s+(-?\d+)\s+(\S+)\s+DO\s+(\d+)\s+BY\s+(\d+)(?:\s+STEP\s+(\d+)\s+(\d+))?", text, re.M):
        site, x, y, orient, nx, ny, sx, sy = m.groups()
        rows.append((int(y), int(x), site, orient, int(nx), int(sx or 0)))
    body = text[text.index("COMPONENTS"):text.index("END COMPONENTS")]
    components = []
    for statement in body.split(";")[1:]:
        words = statement.split()
        if len(words) < 3 or words[0] != "-":
            continue
        status = location = orient = None
        for i, w in enumerate(words):
            if w in ("PLACED", "FIXED", "COVER", "UNPLACED"):
                status = w
                if w != "UNPLACED":
                    location = (int(words[i + 2]), int(words[i + 3]))
                    orient = words[i + 5]
        components.append((words[1], words[2], status, location, orient))
    return units, rows, components


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    sites, macros = read_lef(sys.argv[1])
    units, rows, components = read_def(sys.argv[2])
    rows_at = {}
    for y, x, site, orient, nx, step in rows:
        width = round(sites[site]["size"][0] * units)
        rows_at.setdefault(y, []).append((x, x + (nx - 1) * (step or width) + width, step or width, orient))

    problems = []
    occupied = {}
    checked = 0
    for name, macro, status, location, orient in components:
        info = macros.get(macro)
        if not info or not info["class"].startswith("CORE"):
            continue
        checked += 1
        if status not in ("PLACED", "FIXED") or location is None:
            problems.append(f"{name}: {status or 'no status'}")
            continue
        x, y = location
        width = round(info["size"][0] * units)
        row = next((r for r in rows_at.get(y, []) if r[0] <= x and x + width <= r[1]), None)
        if row is None:
            problems.append(f"{name}: ({x}, {y}) is not inside a row")
            continue
        if (x - row[0]) % row[2]:
            problems.append(f"{name}: x {x} is off the site grid")
        if orient != row[3]:
            problems.append(f"{name}: orientation {orient}, row is {row[3]}")
        occupied.setdefault(y, []).append((x, x + width, name))

    for y, spans in occupied.items():
        spans.sort()
        for (x0, x1, a), (y0, _, b) in zip(spans, spans[1:]):
            if y0 < x1:
                problems.append(f"{a} and {b} overlap at y {y}")

    print(f"{checked} core cells, {len(problems)} problems")
    for p in problems[:20]:
        print("  " + p)
    sys.exit(1 if problems else 0)


if __name__ == "__main__":
    main()
