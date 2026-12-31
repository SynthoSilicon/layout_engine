---
paths:
  - "src/api/**"
  - "src/editing/**"
---

# C++ API, edits and undo

`views.hpp` is the C++ API every front end calls: `le::Session` owns a
`LeHandle`; `ReadView`/`WriteView` hold its lock shared/exclusive and their
members are the operations; `Transaction` groups edits into one undo step;
`Renderer` is the render thread's wait/render/cancel, never opening a view.
Debug builds abort on taking the lock twice (`lock_check.hpp`, called wherever
`LeHandle::mutex_` is taken). `SessionRequests` passes show/close-GUI requests
and queued Tcl commands between threads.

Files by concern: `api.cpp` (I/O, properties and paths, netlist edits, undo),
`input.cpp` (the mouse/key state machine, modes, rulers, Move, Resize,
Delete), `selection.cpp`, `view_options.cpp` (`ViewRenderOptions` from handle
state, pan/zoom/fit, visibility), `settings.cpp` (settings JSON and its
migration), `session.cpp` (the `.led` session JSON), `renderer.cpp`
(`Renderer`, `LeHandle`'s constructor), `extension.cpp`,
`parasitics_ops.cpp` (`check_net_parasitics`), `global_route_ops.cpp`
(`check_global_route`) and `report_ops.cpp` (report
tables, session-only). Shared helpers are in `api_internal.hpp`
(`le::api_detail`).

- **Edits** are `le::edit` (`edit_ops.*`): the generated create/update/delete
  per class (`generated/api/edit_ops_<n>.cpp`, `<Type>Changes` in
  `edit_types.hpp`), the shape ops, selection, the open view, rulers and file
  reads/writes, in native types with `std::expected` errors. They validate,
  bump the mutation version and record undo. Extensions reach them through
  `le::ext::WriteView`.
- **Tokens** (`layer:M1`, `net:u1/n3`) resolve and format in
  `object_tokens.hpp` (`le::tokens`), shared by Tcl and `resolve_token`. A
  token below the current Schematic names an occurrence (`le::Occurrence`, the
  Instances walked), and a `/` within a name is escaped (`net:u1\/n3`), in the
  current Schematic too: resolving sets `Lookup::occurrence`, and formatting names
  objects of Schematics on that walk by its path, so results stay in the
  placement the input named (Schematics are shared per Design). Path searches
  return one token per occurrence.
- **`shape_*` ops** (`shape_ops.hpp`) store each result as a new Shape in the
  current Abstract/Layout's `free_shapes` unless `-parent` says otherwise;
  those are never written by `write_lef`/`write_def`.
- `placement_move.hpp`/`fin_grid.hpp`: Move planning and snapping (SITE rows
  for CORE cells, fin grid, manufacturing grid). `shape_resize.hpp`: Resize
  handles and snapping, also how Move snaps paths/vias.
- **`LeHandle`** (`le_handle.hpp`, opaque outside the module) owns one `Root`,
  `ViewLayerSet`, `ViewRenderPipeline`, `CommandHistory` and all
  view/interaction state. The current Abstract *or* Layout are mutually
  exclusive by convention. Select and Edit mode both change the selection;
  in Edit, an armed Move or Resize takes its clicks first and otherwise stays
  armed on the new selection (`edit_mouse_up_unlocked`). A click on a
  `render=` class's shape selects its object whole (`RenderedObject`).
  Renders and `ReadView`s take `shared_mutex` shared, so the GUI stays live
  during a render; edits take it exclusive.
- Nearly every api file compiles `le_handle.hpp`, so it includes neither
  `view_render_pipeline.hpp` (the handle holds a pointer) nor `geometry.hpp`:
  they take it from 0.9 to 2 GB of compiler memory. Include them in the `.cpp`
  that needs them.
- Vias and via arrays are selectable pieces hit-tested in selection.cpp: their
  geometry comes from `pipelines/via_shapes.hpp`, which `core` can't depend on.
- **Settings:** `settings.json` is versioned by `kSettingsVersion`
  (settings.cpp); each version needs a migration step and a golden file in
  `src/api/tests/fixtures/settings/`.
- **Computed properties** (`computed_properties.hpp`): extensions' getters,
  appended by `object_properties` and compared by `-filter`
  (`api_detail::ComputedLeaves`) under the caller's lock.

## Undo (`src/editing/`)

One `CommandHistory` per handle, of `Transaction`s of `ICommand`s. Every
generated edit and shape op records itself into the recording transaction; a
typed LEF/DEF/Verilog read is one step over its creation journal
(`api/read_command.hpp`). `le_repl_eval`, GUI edits and
`ExtensionContext::write(label)` each bracket one.

- A failed step is rolled back, not kept. One opened inside an open step joins
  it with a savepoint (`CommandHistory::open_scope`) and its `fail()` rolls
  back to that.
- Ids are stable across undo/redo: a recorded delete retires the object
  (`Root::retire`, its slot kept off the free list) and `restore` brings it
  back at the same id and child-list position; a transaction leaving the
  history releases its slots.
- `dispatch_mutation_listeners` (extension.cpp) runs after the lock is released
  (at the end of a typed command) and reopens the step that made the changes
  (`resume_last`), so a listener's edits undo with them. An undo's, a redo's
  or a rollback's changes are flagged `MutationEvent::replay`.
- Inside a step, `le::ext::deliver_waiting_edits` calls listeners early, on the
  step's own thread: `ExtensionContext` before it opens a view, `Session::read`,
  and Tcl before an extension's command or one that reads computed properties.
  `Transaction` calls it before its savepoint, so that failing doesn't undo what
  listeners did about earlier edits. A new way for an extension to read has to
  call it too; core reads (`ReadView(handle)`) don't, so a loop of edits stays
  one call.
