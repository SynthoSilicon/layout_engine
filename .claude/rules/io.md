---
paths:
  - "src/io/**"
  - "src/lefdef/**"
---

# File formats

- `LEFReader`/`LEFWriter`/`DEFReader`/`DEFWriter` are over the vendored
  `lefr*`/`lefw*`/`defr*`/`defw*` APIs in `src/lefdef/` (Si2 6.0.62-p004,
  built by its own Makefiles through `ExternalProject_Add`; never hand-edit).
  `plans/LEFDEF_BUGS.md` lists its bugs and how `src/io/` works around each.
  Its Makefiles race under a parallel jobserver, so those steps force
  `make -j1` with `MAKEFLAGS` unset, and they build in-source and trust
  timestamps, so objects from another toolchain break the build.
- `SVReader`: SystemVerilog/Verilog into the logical model via the slang
  frontend. `read_netlist` elaborates (accurate, intolerant of errors);
  `read_rtl` is syntax-only and stores unsupported content on
  `Instance.rtl_text`. Before elaborating, `read_netlist` takes simple
  instances of leaf cells out of the syntax trees and connects them itself
  (`leaf_instances.*`), which is most of a flat netlist's memory; whatever
  it isn't sure slang would connect the same way stays for slang. Both end
  with `link_unresolved_instances`, which is re-runnable so a later LEF read can resolve standard cells.
- What `read_netlist` can't keep (logic assigns, gates, always blocks,
  wand/tri nets) is listed in `Schematic.left_out`; names that would clash
  once flattened to one string (`\w[0] ` and bit 0 of `w`) are errors.
- `verilog_writer.*`: `write_verilog`, the reverse of `read_netlist`:
  each module once, children first. It never writes a netlist that would read
  back differently: whatever it can't write is an error naming it. A name
  alone decides whether a net is a bus's bit, as it does in the reader.
  A module with no instances is taken to be a cell and not written.
- Parasitics (`RcCorner`, `NetParasitics`, session-only): extractors write and
  timers read them; the contract, SPEF included, is `docs/PARASITICS.md`.
- Global routes (`GlobalRoute`, session-only): global routers write and RC
  estimators read them; the contract is `docs/GLOBAL_ROUTES.md`.
- `liberty_parser.*`, `liberty_function.*`: a streaming Liberty parser (a
  `Visitor`, no tree, `.gz` through zlib) and the Boolean functions in it.
  They touch no database: what a library's timing means is the `liberty`
  extension's, which reads through these (`<le/liberty.hpp>`). A result's
  `sha256` is of the text read, for telling a changed file.
- `native_format.*`: the native `.led` database file (`write_db`/
  `read_db`), columnar and zstd-compressed, driven by codegen's
  `native_tables.hpp`; what is compiled per class is `ClassOps`
  (`native_class_ops.hpp`), instantiated in codegen's
  `native_class_ops_<n>.cpp` so `native_format.cpp` doesn't compile every
  class's; loads older schema versions by name plus the
  migration chain (renames, and `RunCode` data steps hand-written in
  `migration_steps.hpp`). An optional `SESS` chunk keeps the session (open
  view, viewport, current objects, layer/purpose/filter visibility;
  `write_db -no_session` skips it). `db_info` describes a file without
  loading it, including the migrations it needs (`kMigrations`);
  `migrate_db` rewrites one with the current schema. Design in
  `plans/NATIVE_FILE_FORMAT_RESEARCH.md`.

## LEF/DEF notes

- `LEFReader` supports a subset of LEF >= 5.4, tested against
  `src/lefdef/lef/TEST/complete.5.8.lef` plus small fixtures in
  `src/io/tests/fixtures/`. The vendored parser reuses one scratch struct
  per callback and never resets fields - always check the matching
  `has*()` guard before trusting a getter.
- `DEFReader`/`DEFWriter` cover DESIGN/VERSION/UNITS/DIEAREA/ROW/TRACKS/
  GCELLGRID/COMPONENTS/PINS/BLOCKAGES/VIAS/REGIONS/NETS/SPECIALNETS/
  NONDEFAULTRULES. NETS/SPECIALNETS carry routing geometry (with each
  path's routing status, SHAPE and shielded net, and SPECIALNETS RECT/
  POLYGON/VIA statements) only; connectivity comes from `link` against a
  netlist. `read_def -placements_only` (`DEFReader::read_component_placements`
  -> `le::edit::read_def_placements`) instead reads only UNITS/COMPONENTS,
  stopping the parse at END COMPONENTS, and updates an existing Layout's
  same-named Placements as ordinary recorded edits (a component placing
  another cell is an error and skipped). `defrInit` keeps an
  earlier read's callbacks; each read calls `defrUnsetCallbacks` first.
- Routed geometry is a compact `Wire` per (Route, layer, routing status,
  SHAPE, shielded net, TAPER/TAPERRULE): 16-byte int32
  Manhattan segments (a `continues` flag keeps multi-point paths, a
  width index the widths other than the wire's default) and vias referencing a `Via`/
  `LayoutVia`. What a Wire can't hold (diagonal or out-of-range
  segments, via arrays, unknown via names, RECTs, POLYGONs) stays in a
  route Shape on that layer with the same status/SHAPE fields.
  Everything that edits or hit-tests geometry reads a Wire as
  `wire_to_shape`'s Shape (path i, via i, and its status/SHAPE) and
  stores edits back with `shape_to_wire`; selection pieces, chunk sources and shape-op inputs
  carry a Shape or a Wire.
- A Wire's default width (`wire_default_width`) is looked up, not stored: the
  net's rule's for regular wiring, the taper rule's or layer's for tapered
  wiring, the layer's for special wiring. So a change of rule changes the
  wires, and the resolver redraws a changed Net's Routes. A route Shape's
  paths keep the width they were read with.
- DEF values are already in database units; `DEFReader` rescales them
  (`unit_scale_`) when the file's UNITS disagree with the Technology's.
  That includes NONDEFAULTRULES LAYER WIDTH/SPACING/..., which LEF gives in
  microns.
- A net's NONDEFAULTRULE and SHIELDNETs are read onto its `Route`, and `link`
  moves them to the `Net` (`database/net_routing.hpp`): a DEF can be read with
  no netlist, and a Net placed twice can have Routes that differ. The Net's
  win. A DEF naming a rule nothing defines fails to read. `write_def` also
  writes a NETS entry for a top-level Net that has either but no Route; a
  Net below the top with no Route is not written. `Route.shield_nets` is
  something else: the nets that route's own SHIELD wiring shields.
- PINS geometry is stored in design coordinates: `DEFReader` applies
  `Geometry::pin_transform`, `DEFWriter` inverts it.
- `Shape.layer` and `Placement.reference_design` are resolved references:
  the tech LEF must be read before a DEF using its layers, and cells
  before the DEF placing them. A Shape with no physical layer
  (boundary, diearea, placement blockage) sets `Shape.purpose` instead.
