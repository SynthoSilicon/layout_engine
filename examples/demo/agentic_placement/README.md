# Demo: an AI agent writes a placer for Layout Engine

A script for a screen recording. In a fresh container, `le` is installed with
pip and a project is created. Claude Code then writes two Tcl commands in
C++: `proto_place`, a recursive min-cut placer, and `proto_legalize`, which
snaps cells to row sites. They build against Layout Engine's prebuilt SDK and
run on a design of over a million placements, shown in the GUI.

It runs the same way on WSL2 (WSLg) and on Linux (X11), in Docker.

## What you need

- Docker. On WSL2, either Docker Desktop with WSL integration turned on for
  your distro, or Docker Engine installed in the distro.
- Design files in one directory, mounted read-only at `/data`:
  - the technology and standard cell LEF;
  - the gate-level netlist (Verilog);
  - a DEF with the floorplan (DIEAREA, ROWs, PINS) and the components,
    unplaced or placed (`proto_place` replaces their placement).
- A Claude account or an `ANTHROPIC_API_KEY`.

If you don't have a design to hand, `make_large_design.py` writes one from N
copies of a flat netlist (see [Rehearsal design](#rehearsal-design)).

## Before recording (once)

```
./run.sh /path/to/design      # builds the image, opens a shell in it
claude                        # log in once; the login is kept in a volume
```

Exit the shell again. `work/` (beside `run.sh`) is the container's working
directory and keeps the project between runs. Empty it to record from
scratch: `rm -rf work/*`.

## The recording

Each step is one terminal command. Lines marked ✂ take long enough to cut in
editing.

### 1. Install `le` and create a project

```
./run.sh /path/to/design
pip install https://github.com/SynthoSilicon/layout_engine/releases/download/v0.3.1/layout_engine_le-0.3.1-py3-none-any.whl
le init chip && cd chip
le new-extension proto --template command
le add proto --path proto
le install                    # ✂ downloads and verifies the SDK, builds the template (about 80 s)
```

`le install` prints `building the extensions against the Layout Engine 0.3.1
SDK - Layout Engine itself is prebuilt`: only the extension compiles. The SDK
is cached in a volume, so later takes skip the 44 MB download.

### 2. Ask Claude for the placer

```
cd proto && claude
```

Prompt 1:

> Add a Tcl command `proto_place` to this extension. It places the current
> layout's standard cells with recursive min-cut bisection over the linked
> netlist: split the core area and the cells in two, alternating cut
> direction, minimizing the nets cut with Fiduccia-Mattheyses refinement and
> terminal propagation, down to small bins, then spread each bin's cells
> over it. IO pins are fixed anchors; FIXED cells don't move; ignore power
> and ground nets and very high-fanout nets. Make it fast enough for
> millions of cells, report progress and the total half-perimeter
> wirelength before and after, and make the whole placement one undo step.
> Add tests.

✂ Claude reads AGENTS.md and the SDK headers, writes the C++, builds and
tests with `le test proto`. A build after changing the extension's SWIG `.i`
file takes about 75 s, because it recompiles Layout Engine's Tcl wrapper.

Prompt 2:

> Now add `proto_legalize`: move every CORE cell to a free run of sites in a
> row, with the row's orientation, so no two cells overlap, minimizing
> displacement (Abacus or Tetris-style). Report the total and maximum
> displacement. One undo step, with tests.

Prompt 3 (optional, for the GUI):

> Add a window to Layout Engine's GUI for this extension, with a button for
> each of its Tcl commands that runs it.

✂ Claude adds `GUI_SOURCES` to the extension (see `docs/EXTENSION_SDK.md`,
"GUI"); `le install` relinks `le_shell` with it. The buttons run the
commands through the console, so they appear in its history and undo like
typed ones.

### 3. Run it

```
le shell
```

In `le_shell` (`<top>` is the netlist's top module):

```
read_lef -library cells /data/tech_and_cells.lef
read_verilog -netlist -library chip /data/netlist.v     # ✂ 25 s at 1M cells
read_def -library chip /data/floorplan.def
current_schematic [get_schematics -of [get_designs <top>]]
link
open_design chip/<top> -view layout
show_gui                      # then press F in the layout to fit the die
proto_place
proto_legalize
undo                          # back to the global placement
redo
write_def /home/demo/work/placed.def
```

With Prompt 3 done, the extension's window opens with the GUI, docked
where the extension put it (the Window menu reopens it if closed), and its
buttons can stand in for typing `proto_place` and `proto_legalize`.

`show_gui` only works at the interactive prompt, not from a script. Then, on
the host, check the result independently of Layout Engine:

```
python3 check_placement.py /path/to/design/tech_and_cells.lef work/placed.def
# 1007049 core cells, 0 problems
```

### Rehearsal numbers

From the rehearsal on this kit's 1M-cell design: 61 copies of ISPD22
AES_1 (1,007,049 cells, 4,636 IO pins, 1,259 rows). The steps ran natively on
Ubuntu 24.04 under WSL2 (32 threads), with the reference extension built
against a locally made SDK.

| Step | Time |
|---|---|
| `le install` (SDK route, template) | 77 s |
| `read_verilog -netlist` | 25 s |
| `read_def`, `link` | 1.4 s, 2.7 s |
| `proto_place` (24 bisection levels) | 3.5 s |
| `proto_legalize` (0 failures, mean displacement 0.7 µm) | 1.9 s |
| `undo` / `redo` | 0.2 s each |
| `write_def` | 0.4 s |

Memory: the design takes about 2.2 GB, but `read_verilog` peaks at 11.3 GB
while it reads the 188 MB netlist (issue #401). On WSL2, give Linux at least
16 GB (`memory=16GB` under `[wsl2]` in `%UserProfile%\.wslconfig`), or use
fewer copies.

### If a take goes wrong

A working `proto` extension from the rehearsal is kept beside this kit in
`reference/proto` (not committed). Copy its `src`, `include`, `tcl`, `tests`
and `le_extension.cmake` over `work/chip/proto`, then `le test proto`.

## Rehearsal design

`make_large_design.py <netlist.v> <cells.lef> <copies> <out prefix>` writes
`<out>.v` and `<out>.def`. The netlist holds `<copies>` copies of a flat
netlist, every name prefixed `c<k>_`. The DEF has a square floorplan at 70%
utilization, unplaced components, and the pins spread around the edge. From
ISPD22's AES_1 (16,509 cells), 61 copies make about 1M:

```
python3 make_large_design.py AES_1/design_original.v __Nangate/NangateOpenCellLibrary.lef 61 /data/aes_x61
```

## How it works

- `le` comes from the release's pip wheel (`tools/le/build_wheel.py`).
- The extension has no database classes, so `le install` uses the release's
  prebuilt SDK instead of building Layout Engine. It compiles the extension,
  runs SWIG for its Tcl commands and relinks `le_shell` and `le_tcl.so`. See
  "The prebuilt SDK" in `docs/EXTENSION_SDK.md`.
- `le new-extension` writes `AGENTS.md`/`CLAUDE.md`, which tell Claude where
  the SDK's headers and reference are (`.le/sdk/` in the project), how to
  build and test, and the SDK's rules.
- `run.sh` passes the host display through: WSLg's sockets on WSL2, the X11
  socket (with `xhost`) on Linux. Layout Engine renders on the CPU, so Mesa's
  software GL in the container is enough.
