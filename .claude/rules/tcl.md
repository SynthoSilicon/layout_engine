---
paths:
  - "src/tcl/**"
  - "src/database/schema.py"
  - "codegen/codegen/tcl_scope.py"
  - "codegen/codegen/templates/tcl/**"
---

# Tcl surface

- `le_api.i` (SWIG) wraps `le_tcl_shim` into `le_tcl.so`: every command calls
  the C++ views and keeps a failure's reason for `last_error_cmd`.
- `le_tcl_procs.tcl` parses `-flag value` syntax (`_parse_options`/
  `_require_options`, `-help` through `_return_usage_if_help`, shared with the
  generated procs) and builds dicts/lists. Names are domain verbs, with no
  visible handle and friendly ids (`terminal:IN0`).
- Every command registered with `register_command_help` runs under an
  execution trace (the rollback traces) that makes it all or nothing: a
  failing command undoes its own edits while the script keeps what ran before.
- Every `get_<type>` returns its tokens through `sort_tokens_cmd`
  (`token_order.hpp`): once each, by character but numbers by their value.
- `le_repl_eval` is the bracket point that makes a typed command undoable and
  recallable.
- `le_shell.cpp`: a linenoise console on a spawned thread, polling for
  GUI-queued commands; the GUI loop on the main thread (where GLFW wants it);
  one shared `LeHandle` injected via `set_session_handle`.
  `line_display.hpp` draws the line being edited: pasted and recalled text
  as it is, over as many rows as it needs, up to the terminal's height.
- `docs/TCL_COMMANDS.md` is generated: use the `generate-tcl-docs` skill after
  changing a command's help.

## Generated commands

`codegen --target tcl` (the `regen-tcl` skill), run by the build, generates
`<build>/generated/api/` and `<build>/generated/tcl/`: a property table,
friendly-id resolution, `is_child` enumeration, and `get_`/`create_`/
`update_`/`delete_<type>` for every readable `Klass`. `get_<type>` is C++
first (`le::edit::get_<plural>` over a `<Type>Query`, under the shared lock).
`le::ObjectId` (`edit_types.hpp`) is a variant of every readable class's id,
in schema order.

- `Klass.tcl_category` puts a class's generated commands in that section
  of the command reference (`docs/TCL_COMMANDS.md`: Technology, Abstract,
  Layout, Schematic, Liberty, GUI, Settings, General); hand-written commands get
  theirs from `::command_categories` in `le_tcl_procs.tcl`. `le_tcl_help`
  fails on a core command without one.
- Object tokens: a `unique_per_parent` name is `type:NAME` in the current
  Abstract/Layout/Schematic (`tcl_id_scope_field`), else `type:PARENT/NAME`
  under any parent with a named token (`tcl_id_parent_field`; also `NAME`
  within a `has_current_access` parent's current one, whose id the token
  `Lookup` carries via `token_lookup_fields.inc`), else numeric.
- `Klass.has_current_access` (`Technology`/`Abstract`/`Schematic`) adds a
  `current_X ?id?` command; every other `get_<type>`'s default scope (no
  `-of`) derives from these (`codegen/codegen/tcl_scope.py`). Opening a
  Design moves both this and the GUI's `LeHandle::current_abstract()`.
- `create_<type>` has one flag per scalar, per flattenable embedded
  struct, and per list of one (`Field.list_compound_kind()`, e.g.
  `-rects {{{llx lly} {urx ury}} ...}`); `Field.create_excluded` opts a
  field out. An omitted optional flag means unset. Lengths cross in
  microns and areas in square microns; enums by name.
- `update_<type>` mirrors those flags but omitted means unchanged; a list
  flag replaces the whole list. A single-parent class can be reparented.
- `delete_<type>` cascades through `Klass.tcl_child_list_fields()`,
  unrolled at codegen time, recording deepest-first for undo.
- Plain (non-parent) references like `Shape.layer` take a token flag via
  `Field.is_plain_reference_field()`, deliberately separate from
  `get_parent_fields()` (ownership). `occurrence=True` (to a netlist
  class) stores `le::OccurrenceOf<XId>`, `is_list=True` a `std::vector`
  of either (`Field.ref_value_type()`); both are hops, `-of` axes
  (`OfParam.reference`, `le::edit::references`), saved in `.led` files
  (descriptor kind `"occurrence"`: the path's Instance rows, then the
  object's; `codec.hpp`). Property tables name them with
  `reference_tokens` (api.cpp), in the stored occurrence, empty when gone.
- The only hand-written CRUD left is `remove_shape_rect/_polygon/_path`
  (`le::edit::remove_shape_piece`).
