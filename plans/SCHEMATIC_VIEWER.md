# Schematic viewer

Issue #573. A view of a netlist as a schematic, in the core.

## Pull requests

1. **Contents, placement and wiring** (`src/schematic/`, no window). What a
   view shows (`Contents`), the symbols and nets that makes (`build_scene`),
   and where they go (`lay_out`). Blocks open in place. Cells are boxes.
2. **Tcl commands.** A schematic made from chosen objects, adding and hiding,
   a path, a clock network, and an SVG picture; opening and closing blocks;
   tracing fanin and fanout by a number of levels or up to registers and
   ports, which the window's menu does too. Later: grouping.
3. **Drawing and the window.** Opened from the library browser beside the
   Abstract and Layout; pan, zoom, fit, selection shared with Tcl and the
   Property Viewer, double-click to open a block, take a group apart or show
   the rest of a net. The Layers panel shows the rows of the view in front
   (cells, ports, nets, labels, ...).
4. **Symbols from functions.** Reads each cell's functions from Liberty files;
   a drawn gate for each function that is one, a plain box
   for others; registers and latches with their clock marked. Later: symbols for
   wider multiplexers and for cells with two outputs.
5. **Collapsing.** Buses to one thick wire with named branches, the flip-flops of a bus to one
   register, chains of buffers and inverters to one symbol, each opening
   again. This matters most for how a large block reads. Asked for, not done on
   opening a view. Later: the buses of an open block's ports.

2 and 3 don't depend on 4. 5 needs 4 to know what a buffer or a register is.

## What it is mainly for

John, 2026-12-31: showing timing paths and clock networks. Drawn from real
netlists with `schematic_profile --show`, they need:

- Routes in a color each: the data path, and the clock's to its start and end.
  They come from outside (the `sta` extension's paths), as lists of instances.
- How many pins of a net aren't shown, at its driver: a clock buffer's `+26`
  says as much as its registers drawn out.
- A buffer's registers as one symbol (`Contents::group`). A clock of 6 buffers
  and 153 registers drawn in full is 39 times as high as wide; in groups, twice.
  A group is wired only to what drives or loads it: a reset whose driver isn't
  shown tied every group to the others.
- The path in one row (`Contents::set_path`): its cells left to right from start
  to end, and each wire between them a straight line. Everything else goes
  around it.
- Straight long paths. A cell with one wired input and one wired output has
  the two across from each other, whatever its pin order: the drawing of a
  path of 34 cells is a third as high as it was. With more inputs wired, pins
  are in the cell's own order.

## Liberty functions: decided by John, 2026-12-31

Move the parser and the Boolean-function reader of the `liberty` extension into
the core, and leave its timing model where it is. The extension then uses the
core's.

- Those files stand alone: about 1,700 lines, using only the standard library,
  oneTBB and zlib.
- They are fast enough to read whole files and keep only the functions: a
  47 MB CCS library takes 0.1 s, and all of its 137 functions parse.
- A second parser would be a second set of bugs in the same awkward format.
- Merging all of the extension would add 15 database classes and about 3,500
  lines of timing model to every build for the sake of one attribute.

## Placement and wiring

John's grid, with the steps usual for layered drawings:

- **Columns.** Signals run left to right. Loops are broken where the fewest
  connections run backwards, which puts most registers at the left of the logic
  they drive. Breaking them in the order a walk finds them gave 611 columns for
  853 cells, where this gives 10. A node moves right, towards what it drives,
  unless that lengthens more than it shortens; a clock that reaches further
  anyway costs nothing, so registers line up.
- **Order in a column.** Sorted by where nets come from and go to, then
  neighbours swapped, over and over, keeping the fewest crossings seen, and of
  those the shortest wires. Then swaps alone, some of them of neighbours that
  cross as much either way: a net passing a block on the wrong side only gains
  once both ends of it have moved. Small graphs start again from up to seven
  shuffled orders, as where this ends depends on where it starts.
- **Rows.** Each item as near as it can be to where its nets are straight.
- **Spine.** The nodes of a chosen path take columns in its order, even against
  the signals, and rows that make its wires straight, before anything else is
  given a row. A node it passes twice counts the first time.
- **Wires.** One vertical track per net and channel. Lines of two nets never
  overlap; where the rows demand it, a net changes track half way.
- **Open blocks** are laid out on their own first, then placed as one large
  symbol whose pins line up with the ports inside.

Release build, cells from gate-level netlists:

| Symbols | Nets | Crossings | Scene and layout |
|---|---|---|---|
| 40 | 64 | 238 | 12 ms |
| 200 | 319 | 2,934 | 77 ms |
| 853 | 1,028 | 49,845 | 111 ms |
| 2,573 | 2,592 | 395,359 | 273 ms |

(`schematic_profile`, which also draws the result as SVG.)

Looking at both neighbouring columns while sorting, after a few sweeps that
look at one, took the 853-symbol case from 89,297 crossings to 54,221.
Lining registers up, even swaps and new starts then took it to 49,845. Of 15 views of three
netlists, of 12 to 2,500 cells, 11 have fewer crossings than before those, one
as many, and three, all of one netlist, more: 57,576 to 62,221 at 850 cells,
under 1 % at 200 and 2,251.

## Open questions

- Clock, reset and scan nets are most of the long wires. They could be drawn as
  a named stub at each pin above some fanout.
- Adding to a view lays all of it out again, so symbols move. Keeping the order
  of what was there would help tracing.
- A path through a block is straight in each level on its own. From an open
  block's port to the first cell inside, the wire can still step.
