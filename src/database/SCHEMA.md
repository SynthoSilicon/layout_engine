# Schema Overview

How the core classes fit together. For the syntax of `schema.py`, see
[docs/SCHEMA.md](../../docs/SCHEMA.md).

LEF/DEF and Verilog both use different terminology for various aspects of a database. In our database we use the following:

| Class/Struct name | Description                                              | Equivalent           |
| ----------------- | -------------------------------------------------------- | -------------------- |
| Design            | A design containing Abstract, Schematic and Layout views |                      |
| **Logical View**  |                                                          |                      |
| Schematic         | Logical connectivity from Verilog netlist                | Verilog module       |
| Port              | Logical top-level port of a Schematic                    | Verilog input/output |
| Instance          | Logical instance in a Schematic                          | Verilog instance     |
| Pin               | Logical pin on an Instance                               | Verilog instance pin |
| Net               | Logical connects Pins in a Schematic                     | Verilog wire         |
| **Physical View** |                                                          |                      |
| Layout            | Physical place and route data                            | DEF DESIGN           |
| PhysicalPort      | Physical top-level port of a Layout                      | DEF PIN              |
| Placement         | Physical placement of an Instance                        | DEF COMPONENT        |
| Route             | Physical routing of a Net                                | DEF NET/SPECIALNET   |
| Wire              | A Route's Manhattan wiring and vias on one layer         | DEF ROUTED/NEW paths |
| Abstract          | Footprint of cell defined from LEF                       | LEF MACRO            |
| Terminal          | Physical top-level port of an Abstract                   | LEF PIN              |
| TerminalPort      | Physically separate part of a Terminal                   | LEF PORT             |

Note: an `Instance` also stands in for RTL source the SystemVerilog/Verilog
reader couldn't structurally parse/elaborate (invalid syntax, or a
construct this project doesn't model, such as a procedural block) - see
`Instance.rtl_text` - rather than a separate klass, so a connectivity
trace (`Net` → `Pin` → `Instance`) never needs to special-case it.

## LEF Reading Flow

When a LEF is read, if a schematic does not exist for the same design, then it is created with just the Port definitions.

## SystemVerilog Reading Flow

When a SystemVerilog/Verilog file is read (`read_verilog -netlist|-rtl`),
each distinct module becomes a `Design` with a populated `Schematic` -
reusing an existing same-name `Design` if one was already created by an
earlier LEF/DEF/SystemVerilog read, the same reuse-not-duplicate rule the
LEF Reading Flow above follows. A module referenced by name but not
defined in the files being read (the common case for a real gate-level
netlist referencing standard cells) becomes an `Instance` whose
`reference_design` stays unresolved until a later read (of a defining
SystemVerilog file, or the cell's own LEF) supplies a matching `Design` -
see `link_unresolved_instances` (the `link` TCL command).

`-netlist` fully elaborates the design (accurate parameter/generate-block
resolution, so instance counts/names are correct) but does not tolerate
errors in a module's own structural content (ports/parameters/generate/
instantiation). A bus port gets one `Pin` per bit, connected through
concatenations and part-selects; a connection it can't split into nets and
constants fails the read. An `assign` of one net to another keeps both
`Net`s and sets the driven one's `joined_to`; one of a constant sets its
`constant`, as `supply0` and `supply1` do; one of logic is left out with a
warning, and `Schematic.left_out` says so. An `Instance` or `Net` declared in a generate
block is named with its block (`g[0].u`, `b.w`; an unnamed block is
`genblk1`, ...). An instance array becomes its `Instance`s (`u[1]`,
`u[0]`), each with its own bits; built-in gates are left out with a warning.
`Instance.parameters` keeps the parameter values an instance is given.
`Instance.dont_touch` and `Instance.size_only` tell optimization what it may do
with an instance; nothing in the core acts on them, so any edit is still allowed.
`-rtl` is syntax-only (no elaboration - a parameter-driven
port width isn't evaluated) and tolerant: a module whose header isn't
ANSI-style or has its own diagnostic becomes a single opaque `Instance`
for the whole body; otherwise each top-level member is either a
diagnostic-clean instantiation (extracted normally) or its own opaque
`Instance` (procedural blocks, assigns, generate constructs, or an
instantiation with its own diagnostic).
