#!/usr/bin/env python3
"""A large, unplaced test design: N copies of a flat gate-level netlist.

Reads a flat Verilog netlist (one module of standard-cell instances, e.g.
ISPD22's AES_1 design_original.v) and the LEF of its cells, and writes:

- <out>.v: one module, <top>_x<N>, holding N copies of the netlist, every
  net, port and instance name prefixed with c<k>_;
- <out>.def: its floorplan - DIEAREA, rows of the LEF's core site sized for
  the cells at the given utilization (alternating FS/N, the first FS), every
  instance as an UNPLACED component, and every port as a pin spread around
  the die's edge on the given layer.

Usage: make_large_design.py <netlist.v> <cells.lef> <copies> <out prefix>
           [--utilization 0.7] [--pin-layer metal3]
"""
import argparse
import math
import re
from pathlib import Path

DBU = 2000  # DEF database units per micron
KEYWORDS = {"module", "endmodule", "input", "output", "inout", "wire", "assign", "supply0", "supply1", "tri"}
TOKEN = re.compile(r"(\\\S+\s)|(\.[A-Za-z_][\w$]*)|([A-Za-z_][\w$]*)|(\d+'[bBdDhHoO][0-9a-fA-FxXzZ_]+)|(.)", re.S)
INSTANCE = re.compile(r"^\s*([A-Za-z_][\w$]*)\s+(\\\S+\s|[A-Za-z_][\w$]*)\s*\(")


def read_lef(path: Path):
    """(cell -> (width, height) in microns, core site (name, width, height))."""
    text = path.read_text()
    cells = {m.group(1): (float(m.group(2)), float(m.group(3)))
             for m in re.finditer(r"^MACRO\s+(\S+)(?:(?!^END\s+\1).)*?^\s*SIZE\s+([\d.]+)\s+BY\s+([\d.]+)", text, re.M | re.S)}
    site = re.search(r"^SITE\s+(\S+)(?:(?!^END).)*?CLASS\s+CORE(?:(?!^END).)*?SIZE\s+([\d.]+)\s+BY\s+([\d.]+)", text, re.M | re.S | re.I)
    if site is None:
        raise SystemExit(f"{path}: no CORE site")
    return cells, (site.group(1), float(site.group(2)), float(site.group(3)))


def split_netlist(text: str):
    """(module name, port names, body after the port list up to endmodule)."""
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    header = re.search(r"\bmodule\s+(\S+)\s*\((.*?)\)\s*;", text, re.S)
    ports = [p.strip() for p in header.group(2).split(",") if p.strip()]
    body = text[header.end():text.index("endmodule", header.end())]
    return header.group(1), ports, body


def prefixed(name: str, prefix: str) -> str:
    """A Verilog identifier with the prefix; escaped ones stay escaped."""
    return f"\\{prefix}{name[1:]}" if name.startswith("\\") else prefix + name


def def_name(verilog_name: str) -> str:
    """DEF's spelling of a Verilog instance name (escaped: brackets escaped instead)."""
    if verilog_name.startswith("\\"):
        return verilog_name[1:].strip().replace("[", "\\[").replace("]", "\\]")
    return verilog_name


def rewrite(body: str, prefix: str, instances: list) -> str:
    """The body with every net/port/instance name prefixed; appends (instance, cell) to `instances`."""
    out = []
    for line in body.splitlines(keepends=True):
        cell_span = None
        m = INSTANCE.match(line)
        if m and m.group(1) not in KEYWORDS:
            cell_span = m.span(1)
            instances.append((prefixed(m.group(2), prefix), m.group(1)))
        pieces = []
        for t in TOKEN.finditer(line):
            escaped, pin, ident, _number, _other = t.groups()
            text = t.group(0)
            if escaped:
                text = prefixed(escaped, prefix)
            elif ident and ident not in KEYWORDS and t.span() != cell_span:
                text = prefix + ident
            pieces.append(text)
        out.append("".join(pieces))
    return "".join(out)


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("netlist", type=Path)
    p.add_argument("lef", type=Path)
    p.add_argument("copies", type=int)
    p.add_argument("out", type=Path)
    p.add_argument("--utilization", type=float, default=0.7)
    p.add_argument("--pin-layer", default="metal3")
    a = p.parse_args()

    cells, (site, site_w, site_h) = read_lef(a.lef)
    module, ports, body = split_netlist(a.netlist.read_text())
    directions = {}
    for m in re.finditer(r"^\s*(input|output|inout)\s*(\[\s*(\d+)\s*:\s*(\d+)\s*\])?\s*([^;]+);", body, re.M):
        for name in m.group(5).split(","):
            bits = [None] if m.group(2) is None else range(min(int(m.group(3)), int(m.group(4))), max(int(m.group(3)), int(m.group(4))) + 1)
            directions[name.strip()] = (m.group(1), list(bits))

    top = f"{module}_x{a.copies}"
    instances: list = []
    all_ports = []
    with open(a.out.with_suffix(".v"), "w") as v:
        prefixes = [f"c{k}_" for k in range(a.copies)]
        port_names = [prefixed(port, pre) for pre in prefixes for port in ports]
        v.write(f"module {top} (\n\t" + ",\n\t".join(port_names) + ");\n")
        for pre in prefixes:
            v.write(rewrite(body, pre, instances))
            for port in ports:
                direction, bits = directions[port]
                for bit in bits:
                    all_ports.append((prefixed(port, pre) + ("" if bit is None else f"[{bit}]"), direction))
        v.write("endmodule\n")

    missing = sorted({c for _, c in instances if c not in cells})
    if missing:
        raise SystemExit(f"cells not in {a.lef}: {', '.join(missing[:10])}")
    area = sum(cells[c][0] * cells[c][1] for _, c in instances)
    side = math.sqrt(area / a.utilization)
    rows, sites = math.ceil(side / site_h), math.ceil(side / site_w)
    margin = 10.0
    core_w, core_h = sites * site_w, rows * site_h
    die = (round((core_w + 2 * margin) * DBU), round((core_h + 2 * margin) * DBU))
    origin = (round(margin * DBU), round(margin * DBU))

    with open(a.out.with_suffix(".def"), "w") as d:
        d.write(f"VERSION 5.8 ;\nDIVIDERCHAR \"/\" ;\nBUSBITCHARS \"[]\" ;\nDESIGN {top} ;\nUNITS DISTANCE MICRONS {DBU} ;\n\n")
        d.write(f"DIEAREA ( 0 0 ) ( {die[0]} {die[1]} ) ;\n\n")
        step = round(site_w * DBU)
        for r in range(rows):
            y = origin[1] + round(r * site_h * DBU)
            d.write(f"ROW CORE_ROW_{r} {site} {origin[0]} {y} {'FS' if r % 2 == 0 else 'N'} DO {sites} BY 1 STEP {step} 0 ;\n")
        d.write(f"\nCOMPONENTS {len(instances)} ;\n")
        for name, cell in instances:
            d.write(f"- {def_name(name)} {cell} ;\n")
        d.write("END COMPONENTS\n\n")
        # Pins evenly around the edge, counter-clockwise from the lower-left corner.
        perimeter = 2 * (die[0] + die[1])
        d.write(f"PINS {len(all_ports)} ;\n")
        for i, (name, direction) in enumerate(all_ports):
            t = int(perimeter * (i + 0.5) / len(all_ports))
            if t < die[0]:
                x, y, orient = t, 0, "N"
            elif t < die[0] + die[1]:
                x, y, orient = die[0], t - die[0], "W"
            elif t < 2 * die[0] + die[1]:
                x, y, orient = 2 * die[0] + die[1] - t, die[1], "S"
            else:
                x, y, orient = 0, perimeter - t, "E"
            net = name.lstrip("\\").strip()
            d.write(f"- {def_name(name)} + NET {def_name(name)} + DIRECTION {direction.upper()} + USE SIGNAL\n"
                    f"  + LAYER {a.pin_layer} ( -70 0 ) ( 70 140 )\n  + PLACED ( {x} {y} ) {orient} ;\n")
        d.write("END PINS\n\nEND DESIGN\n")
    print(f"{top}: {len(instances)} instances, {len(all_ports)} pins, {rows} rows of {sites} {site} sites, "
          f"die {die[0] / DBU:.1f} x {die[1] / DBU:.1f} um")


if __name__ == "__main__":
    main()
