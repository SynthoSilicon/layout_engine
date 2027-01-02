---
paths:
  - "src/database/**"
  - "codegen/**"
---

# Database and codegen

`schema.py` is the source of truth; the build generates code from it into
`<build>/generated/{database,api,tcl}` (included as
`"generated/<module>/..."`), running the in-tree codegen (`le_codegen`)
whenever `schema.py`, its history, its migrations or `codegen/` change.
`database.hpp` is the single public include.

Hand-written here:
- `filter.hpp`: the `-filter` expression parser/evaluator and property-path
  resolver.
- `library_helpers.hpp`: get-or-create Library/Design by name, for every reader.
- `hierarchical_resolver.hpp`, `schematic_layout_linker.hpp`,
  `rename_propagation.hpp`: Schematic<->Layout linking (design in
  `plans/LINKING_STRATEGY_RESEARCH.md`).
- `wire_helpers.hpp`: Wire <-> Shape conversion, `WireBuilder`, `GeometryId`
  (a Shape or a Wire).
- `flat_connectivity.*`: `FlatConnectivity`, one top Design's nets merged
  across hierarchy, as dense indices, from Schematics plus leaf cells'
  Terminals (never Placements), and by `Net.joined_to` (a Verilog
  `assign`). Built by `Read/WriteView::connectivity`,
  cached on the `LeHandle` per top and leaf set, and patched from the change
  log as each write ends (`update`: stable indices, removed objects left as
  dead slots, `changes_since(version)`); copy-on-write if a snapshot is still
  held, rebuilt (in parallel) when a change alters how segments merge. An
  object's index is its occurrence's first one plus its position in its
  Schematic, so look-ups are arrays, not maps. Tcl: `get_pins
  -leaf`, `get_nets -connected`, a Net's `.canonical_net`/`.segments`.

## Codegen

`codegen/` is this project's fork of
[cmg](https://github.com/johndru-astrophysics/cmg) (INDEXED_POOLS).
`codegen/codegen/schema.py`'s `Klass`/`Field` are the model and its derived
queries; `codegen/codegen/emitters/` holds the code emitted from it, which
templates call as `emit.<module>.<function>(klass)`, each unit tested in
`codegen/tests/test_emitters.py`. Every `Klass` becomes an `XxxData` struct,
an `XxxId` `{index, generation}` handle and a generational `Pool`, unless
`has_pool=False` (an embedded value type like `Point`). `Root` owns every
pool and index: `create_x`/`get_x`/`update_x`/`delete_x`, each `update_x`
parameter a `std::optional` (present means apply). Its per-class members
compile once, in the `root_<n>.cpp` files, since every translation unit
includes `root.hpp`: don't make them inline. Each class's `.led` save and
load code is in `native_class_ops_<n>.cpp`, which the `io` library compiles.
How many files of each numbered kind there are follows from the size of the
code (`codegen/codegen/split.py`): CMake asks codegen (`--target filecounts`)
each time it configures, so extensions' classes add files, not bigger ones.

`docs/SCHEMA.md` is the users' reference for `Klass`/`Field`: update it with
any change to their options or types (`test_schema_doc.py` checks it lists
them all and that its examples generate). A type or option value codegen
can't handle gets a check in `codegen/codegen/validation.py`, so it fails as
an error naming the class and field, not as a Python exception or C++ that
doesn't compile.

To change the schema, use the `regen-database` skill: codegen fingerprints it
against `src/database/schema_history/` and fails the build on a change
without a version bump, or a version without its migration.

- `unique_per_parent` (with `index=True`) makes `create_x` fail on a sibling
  name clash.
- `Klass.create_check`/`update_check`/`delete_check` name hand-written
  `le::edit` functions run before anything changes, so Tcl, the GUI and
  extensions share one rule (a FIXED/COVER placement keeps its location until
  unlocked). Extensions' classes also run checks registered at run time
  (`api/edit_checks.hpp`).
- A class pair may have several parent/`is_child` relationships;
  `Klass.link()` pairs each `is_child` field with the parent field whose
  `parent=` names it.
- `owner=True` parent fields (Shape's) share one stored `owner` member
  (`ShapeOwner`), so at most one is set. Read with accessors
  (`shape.route()`), build with `ShapeOwner::route(id)`, move with
  `Root::set_shape_owner`. Tcl flags and filter hops keep the field names. An
  extension class owning Shapes gets a synthesized owner option.
- Physical quantities (`UNIT_TYPES`: `time`, `capacitance`, ...) are SI
  doubles tagged with a unit; the Tcl shim, `object_properties` and `-filter`
  convert to and from the session's `UserUnits` (`api/user_units.hpp`).
  Pooled classes only (`UnitFieldsRule`); a list converts each element.
- `undoable=False` keeps a class's edits out of undo (validated and logged,
  never recorded; `UndoableParentsRule`). `tcl_create`/`tcl_update`/
  `tcl_delete=False` drop a Tcl command, `Field.read_only` its update flag.
- `create_<type>_batch` is all or nothing: one `ChangeOp::BULK` entry, one
  undo step.
- `inverse="name"` on a plain, single reference adds a derived, unordered
  list to the referenced class (`Pin.net` -> `Net.pins`): it owns nothing, is
  left out of cascades, scopes and the descriptor, and is rebuilt on load. A
  deleted target keeps the objects still naming it. Change such a field only
  through `update_<type>` (`InverseFieldsRule`).
- `shared_array=True` stores a `SharedArray<T>` (one pointer, immutable,
  reference-counted), saved in files as a list (`SharedArrayFieldsRule`).
- `unset_elements=True` on a list of references lets an element be unset, for
  a list that runs beside others (`NetParasitics.cc_other`); properties then
  show an unset or deleted one as `{}`.
- `persistent=False` keeps a class, and the structs/enums only it uses, out of
  the native format and the schema fingerprint: no version bump or migration.
  A persistent class can't store one (`PersistentFieldsRule`).
- `Root::change_log()` is a fixed ring recording every generated
  create/update/delete with its owner(s), so consumers update incrementally.
  Bulk operations (every read, `link`) saturate it: "everything changed".
  `changed_since(klass, sequence)` still answers for a class when the ring has
  wrapped: ask it before starting over on a failed `covers`.
- Every create field needs an `example` differing from the value it has when
  left out; codegen fails without one (`codegen/codegen/edit_op_tests.py`)
  and generates create/update/delete/undo/redo tests from them
  (`GeneratedEditOps`, in `backend_tests`; an extension's in
  `<name>_generated_tests`).
