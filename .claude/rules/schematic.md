---
paths:
  - "src/schematic/**"
---

# Schematic

What a schematic view shows and where it goes; no drawing. Links `database`
only. Design and next steps: `plans/SCHEMATIC_VIEWER.md`.

- `Contents`: the Instances shown per occurrence, the top Ports, and the
  opened blocks. Ids only, never validated; what was shown in a closed block is
  remembered. `build_scene` skips ids that are gone.
- `Contents::group`: Instances drawn as one symbol, such as a clock buffer's
  registers. Its pins are merged by name, one for each net wired to something
  else shown and one with a `count` for the rest.
- `Contents::set_path`: the pins of a route, such as a timing path's, from
  start to end. Its Instances are drawn in one row (`GridGraph::spine`), each
  wire of it a straight line; what is gone or not shown is left out.
- `build_scene`: one `SceneLevel` per occurrence shown, `levels[0]` the top.
  Nets are a Schematic's own, joined by `Net.joined_to`; nothing is merged
  across hierarchy, as an open block's pins meet its level's port symbols.
  Supplies and constants are text at the pin (`tied_to`), never wires.
- `lay_out` (`grid_layout.*`) knows no database: boxes, pins on rows, nets. A
  net crossing a column takes a row of it (a pass), handled like a node, so
  feedback needs no case of its own. Pins are at even y; odd y is for a net
  that changes track.
- `tests/layout_checks.hpp` checks any layout line by line (no overlaps, every
  pin reached, junctions); use it for each new kind of graph.
- `schematic_profile` times a netlist and draws it as SVG: look at the picture
  after changing the layout, as fewer crossings can still read worse.
