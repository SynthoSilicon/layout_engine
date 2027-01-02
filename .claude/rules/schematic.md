---
paths:
  - "src/schematic/**"
---

# Schematic

What a schematic view shows, where it goes, and a picture of it. Links
`database`, and `io` and `liberty` for what cells do. Design and next steps: `plans/SCHEMATIC_VIEWER.md`.

- `Contents`: the Instances shown per occurrence, the top Ports, and the
  opened blocks. Ids only, never validated; what was shown in a closed block is
  remembered. `build_scene` skips ids that are gone.
- `Contents::group`: Instances drawn as one symbol, such as a clock buffer's
  registers. Its pins are merged by name, one for each net wired to something
  else shown and one with a `count` for the rest.
- `collapse.*` groups the registers of a bus and buffer chains, once, as shown
  then; a group that is a chain (`buffer_chain`, asked anew for each scene) is
  drawn as one buffer (`SceneSymbol::is_chain`). A chain hides an even number
  of inverters, so its buffer never inverts: an odd one is left drawn at an
  end. Chains on the path collapse too, its other cells never.
  `CollapseOptions::trees` groups all the buffers one net leads to, and the
  registers they clock by Design, whatever groups they are in (off by default).
  A group of it is an even number of inverters deep (`buffer_tree`, asked anew
  for each scene too), or only inverters beside each other, whose inputs are
  all outputs of one other group: `SceneSymbol::is_tree`. Its leaf nets are
  never bits of a bus (`takes_bit`); each set of them that a shown load is on
  has an output and a `SceneNet` (`of_tree`) of its own, made by `add_trees`
  after all other symbols. A net that something else drives too stays
  single.
  Registers of one bus are kept apart by their clock, set or reset nets only as
  `CollapseOptions::split` says (the session's setting
  `schematic_register_split`, all off by default); a pin with several nets is
  then drawn once per net, named by its bits (`CK[3:0]`).
- Buses are a flag (`Contents::set_joins_buses`), worked out for each scene: pins
  or top ports that are bits of one bus are one end, as are the data pins of a
  grouped register whether the flag is set or not. Its `Bits` are signals from
  left to right, as names have them (`[7:0]`, or `[0:7]` where a PortBus or
  NetBus is declared so). `SceneBuilder::connect` makes one net of the ends with
  the same bits in the same order; others get theirs through a `BUS_TAP`, a node
  of the graph without an object, whose names say the order (`bits_name`). So a
  signal may be in several `SceneNet`s; `tap_wires` are the lines inside taps,
  drawn and picked as their nets'. Never the path's nets, nor an open block's pins
  and ports. Use `objects_of` for what a symbol, pin or net stands for (`bits`,
  `ports`).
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
- `routes.*` fills a `Contents` with a path (finding the pins of the blocks it
  crosses) or a clock network (from a `FlatConnectivity`: on through cells with
  one input and those named, each net's end cells grouped by Design), or the
  fanin or fanout of objects (`show_fan`, up to cells with a state).
  `SceneNet::on_path` is the path's part of a net's wires. `svg.*` draws a
  `Scene`.
- The session's `Contents` is `LeHandle::schematic_contents`
  (`WriteView::set_schematic_contents`), changed by the `schematic_*` Tcl
  commands and the GUI's schematic window: not undone, not saved, forgotten by
  `read_db`. `schematic_version` counts its changes.
- `cell_logic.*` finds the gates of a Liberty function from its truth table, so
  that how a library writes it doesn't matter; a function that needs an input
  twice, or has more than 12, has none and its cell is a box.
  `symbol_drawing.*` makes the lines, in grid units from the symbol's first pin
  row; `SceneSymbol::drawing` is one of `Scene::drawings`. The session's
  library is `LeHandle::cell_logic` (Tcl `read_liberty`, whole or with `-symbols`; both go through `understand`), counted by
  `cell_logic_version`.
- `pick.*`: what of a `Scene` is at a point or in a rectangle, and the netlist
  objects it stands for (`SchematicObject`, a selection entry), by
  `SchematicLayer`, the rows of the Layers panel. An open block is hit at its
  title only.
- `schematic_profile` times a netlist and draws it as SVG: look at the picture
  after changing the layout, as fewer crossings can still read worse.
