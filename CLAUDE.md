# Layout Engine

C++23 EDA layout tool: reads LEF/DEF and SystemVerilog into an in-memory
database, renders it through a layer-based, Blend2D-backed pipeline, and
edits it from a Tcl shell (`le_shell`) with a Dear ImGui window. The goal is
an architecture for editing hierarchical designs with millions of objects.
User-facing docs live in `docs/` (build, extension SDK, Tcl command
reference, releasing) and never link into `plans/`, which holds design docs,
research and benchmark history (`plans/LEFDEF_BUGS.md` lists the vendored LEF/DEF parser/writer bugs and how
`src/io/` works around each).

## Requirements (non-negotiable)

- Target: Linux servers, little/no GPU. Optimize for memory and CPU, not GPU.
- Tests are written alongside the code they cover, not after.
- Performance decisions must be backed by a benchmark, not intuition.
- C++23. Keep abstractions minimal and justified by present, not hypothetical, needs.
- Keep responses and docs concise.

## Layout

Each module's tests live beside it in `tests/` (hand-written GTest).
Tests run in parallel, one process each, and other build trees may run them
at the same time: scratch files go through `le::test::scratch_path`
(`src/test_support/scratch_dir.hpp`, a directory per process), Tcl tests use
`[pid]` or `file tempfile`. `scripts/check_test_scratch_paths.py` (a ctest)
fails on a temp path that isn't unique to its process.

- `src/database/` — the object-pool database. `schema.py` is the source of
  truth; the build generates code from it into
  `<build>/generated/` (see Database codegen). `database.hpp` is the single public include. Also
  hand-written helpers: `filter.hpp` (the `-filter` expression parser/
  evaluator and property-path resolver), `library_helpers.hpp`
  (get-or-create Library/Design by name for every reader),
  `hierarchical_resolver.hpp`/`schematic_layout_linker.hpp`/
  `rename_propagation.hpp` (Schematic<->Layout linking, design in
  `plans/LINKING_STRATEGY_RESEARCH.md`), `wire_helpers.hpp` (Wire <->
  Shape conversion, `WireBuilder`, and `GeometryId`, a Shape or a Wire),
  `flat_connectivity.*` (`FlatConnectivity`: one top Design's nets merged
  across hierarchy with their leaf pins and top ports, leaf/hierarchical
  occurrences, as dense indices, from Schematics plus leaf cells'
  Terminals (never Placements); built by `Read/WriteView::connectivity`
  and cached on the `LeHandle` per top and leaf set, then patched from
  the change log (`FlatConnectivity::update`: stable indices, removed
  objects left as dead slots, `changes_since(version)` for engines) as
  each write ends, copy-on-write if a snapshot is still held; rebuilt when
  a change alters how segments merge; Tcl `get_pins
  -leaf`, `get_nets -connected`, a Net's `.canonical_net`/`.segments`).
- `src/geometry/` — `Geometry`, a Boost.Geometry wrapper over the
  database's `Point`/`Rect`/`Polygon`/`Path`/`Shape`: all static, one
  header per concern (`geometry_core.hpp` bboxes and Boost conversions,
  `transforms.hpp`, `piece_hit_test.hpp`, `label_placement.hpp`,
  `iterate_expansion.hpp`, `area_ops.hpp` booleans/conversions/sizing on
  a Shape's merged area, a holed result emitted as exact rects since
  `Polygon` can't hold a hole), each a class `Geometry` derives from, so
  callers include `geometry.hpp` and write `Geometry::name`.
  `placement_geometry.hpp` (which view a placed Design resolves to;
  placement world bboxes) and `row_geometry.hpp` (a Row's synthesized
  footprint) serve both `api` and `pipelines`. Nothing here writes to a
  Root.
- `src/core/` — header-only code needed by more than one other module
  that isn't geometry: `saved_value_check.hpp` (stale-cache checks, see
  Build), `flightlines.hpp` (net connections of the selected placements), `object_filters.hpp` (the Layers panel's value filters:
  Placement type/status, Route use, and a route Wire's or Shape's routing
  status/SHAPE), `session_types.hpp` (session state the SDK also names:
  `SelectedObject`/`ShapePiece`, `PlacementSnap`, `Ruler`, `ViewState`/`ViewFlip`,
  `LefLayerWriteMode`). Code only one module uses lives in that module.
- `src/pipelines/` — the render pipeline, one oneTBB `flow::graph`
  (`ViewRenderPipeline`, design in `plans/PIPELINE_REFACTOR.md`):
  `LayerGenerationStage` -> `HierarchyResolverStage` -> `ViewportCullStage`
  -> `RasterizeBlend2DStage` -> `ComposeStage`. Every stage is a
  `MemoizingStage` (`tbb_core.hpp`) that recomputes only when its input
  version or the options it reads (`options_did_change`) change;
  `ViewRenderOptions` (`pipeline_options.hpp`) is the one shared options
  type. A stage's dependencies travel in `data`, not `options`.
  - `HierarchyResolverStage` walks `Placement -> Design` from the top level,
    one hop per unit of `hierarchy_depth`, resolving each Abstract/Layout
    once however often it's placed. After an edit it updates incrementally
    from the Root change log: a node's shapes are immutable shared
    `ViewShapeChunk`s (a Layout's fixed chunks plus spatial tiles of ~2000
    routes/placements), and only touched chunks rebuild; anything it can't
    place falls back to a full resolve (`last_compute_was_incremental()`).
    Classes with `render=` (`generated/pipelines/renderable_classes.hpp`)
    each get a fixed chunk after the core four (or, with `tiled=True`,
    spatial tiles after the placement tiles) and a pseudo-row; with
    `per_layer=True` also a column on every physical layer's row, the
    pseudo-row keeping shapes with no such layer
    (`ViewLayerSet::renderable_view_layer`); with `label_field` a label
    per object and row, placed like a pin's; `outline_color`/`fill_color`/
    `fill_pattern` its default style (`pipelines/render_style.hpp`), else
    the palette's. Nothing core is hand-written per class.
    Chunks carry `ChunkSources` so Layout-view selection queries the last
    resolved render tree (`ViewRenderPipeline::resolved_output()`, selection.cpp's
    `layout_candidates`) instead of scanning the Layout.
  - `ViewportCullStage` prunes to the viewport with per-node spatial
    indexes; sub-pixel placements are culled whole.
    It also applies the Layers panel's value filters (`hidden_objects`):
    hidden placements aren't descended into, and per-chunk
    `ChunkVisibility` masks (cached per chunk, from `ChunkSources`) tell
    Rasterize which route shapes and placement rects to skip - a toggle
    never re-resolves.
  - `RasterizeBlend2DStage` rasterizes each node's own shapes to a
    `BLImage` (fill patterns, port markers, the background grid for the
    top level) and records their labels (`NodeLabel`); `ComposeStage`
    composites children, draws every label upright over the result once
    per visible instance big enough to read (a cached monospace glyph
    atlas), then the overlays (selection, flightlines,
    Move ghost, Resize hover, cursor box, rulers, drag rectangle), then
    extensions' (`ViewRenderOptions::extension_overlays`, from
    `Registry::add_overlay`; `le/extension_overlay.hpp`).
  - `via_shapes.hpp` expands vias/via arrays at render time;
    `draw_helpers.hpp` holds style constants and shared drawing helpers.
  - `view_style.hpp` — `ViewLayerSet`/`ViewLayer`: the rendering-layer
    concept, distinct from LEF/DEF layers. `ViewLayerPurpose` is an
    application-owned enum generated from `schema.py`'s `purposes`
    (`codegen --target render` -> `generated/pipelines/view_layer_purpose.hpp`,
    with each purpose's label and visible/selectable defaults): per physical Layer `TERMINAL`/`OBSTRUCTION`/
    `TRACK_PREFERRED`/`TRACK_NON_PREFERRED`/`ROUTING_BLOCKAGE`/`ROUTE`/
    `CUSTOM_SHAPE`, plus pseudo-rows with no Layer (`ROW`, `BOUNDARY`,
    `PLACEMENT`, `GCELLGRID`, `PLACEMENT_BLOCKAGE`, `REGION`, `DEBUG`,
    `FLIGHTLINE`, `PORT_MARKER`). Its raw ordinals never leave the process;
    the GUI and Tcl show its label (`kViewLayerPurposes`), and anything
    persisted uses the label. Each Layer gets one palette color shared by its
    columns; `FillPattern` distinguishes them. User-picked colors
    (`LeHandle::layer_color_overrides`) are applied on top.
  - `pipelines.cpp` is the module's one compiled TU
    (`default_blend2d_font_face()`, loading the bundled font from
    `LE_FONT_DIR` = `assets/fonts/`).
- `src/io/` — every file format:
  - `LEFReader`/`LEFWriter`/`DEFReader`/`DEFWriter` over the vendored
    `lefr*`/`lefw*`/`defr*`/`defw*` APIs. See "LEF/DEF notes" below.
  - `SVReader`: SystemVerilog/Verilog into the logical model
    (`Schematic`/`Port`/`Net`/`Instance`/`Pin`) via the slang frontend.
    `read_netlist` elaborates (accurate, intolerant of errors); `read_rtl`
    is syntax-only and stores unsupported content on `Instance.rtl_text`.
    Both end with `link_unresolved_instances`, which is re-runnable so a
    later LEF read can resolve standard cells.
  - `native_format.*`: the native `.led` database file (`write_db`/
    `read_db`), columnar and zstd-compressed, driven by codegen's
    `native_tables.hpp`; loads older schema versions by name plus the
    migration chain (renames, and `RunCode` data steps hand-written in
    `migration_steps.hpp`). An optional `SESS` chunk keeps the session (open
    view, viewport, current objects, layer/purpose/filter visibility;
    `write_db -no_session` skips it). `db_info` describes a file without
    loading it, including the migrations it needs (`kMigrations`);
    `migrate_db` rewrites one with the current schema. Design in
    `plans/NATIVE_FILE_FORMAT_RESEARCH.md`.
- Parasitics (`RcCorner`, `NetParasitics`, session-only; contract in
  `docs/PARASITICS.md`): extractors write and timers read them;
  `le::edit::check_net_parasitics` (`api/parasitics_ops.cpp`) checks a
  network's shape, and `<le/parasitics.hpp>`'s `ParasiticsBuilder` builds
  one for the SDK.
- Report tables (`ReportTable`, session-only): `api/report_ops.cpp`
  (`le::edit::replace_report_table`, `delete_report_tables_by_source`,
  `report_table_csv`/`write_report_csv`), the Tcl `replace_report_table`/
  `delete_report_tables`/`write_report_csv`, and the GUI's Reports panel
  (`gui/components/reports_panel.*`).
- `src/editing/` — undo/redo: `CommandHistory` (one per handle),
  `Transaction`, `ICommand`. Every generated create/update/delete and
  shape op records itself into the recording transaction (in `le::edit`,
  below), and a typed LEF/DEF/Verilog read is one step over its creation
  journal (`api/read_command.hpp`); `le_repl_eval`, GUI edits (Move, Resize, Delete) and
  `ExtensionContext::write(label)` bracket one. A failed step is rolled
  back, not kept; a `Transaction`/`write(label)`/`OwnStep` opened inside
  an open step joins it with a savepoint (`CommandHistory::open_scope`)
  and its `fail()` rolls back to that. In Tcl, every command registered
  with `register_command_help` runs under an execution trace that does the
  same (`le_tcl_procs.tcl`'s rollback traces), so a failing command undoes
  its own edits while the user's script keeps what ran before it. Ids are stable across
  undo/redo: a recorded delete retires the object (`Root::retire`, its
  slot kept off the free list) and undo/redo `restore` it at the same id
  and child-list position; a transaction leaving the history releases
  its slots.
- `src/api/` — `views.hpp`, the C++ API (`views.cpp`) every front end
  calls: `le::Session` owns a `LeHandle`; `ReadView`/`WriteView` hold its
  lock shared/exclusive and their members are the operations (over
  `le::edit`); `Transaction` groups edits into one undo step; `Renderer` is
  the render thread's wait/render/cancel, never opening a view. Taking
  the lock on a thread that already holds it deadlocks; debug builds abort
  instead (`lock_check.hpp`, called wherever `LeHandle::mutex_` is taken).
  `SessionRequests` passes show/close-GUI requests and queued Tcl commands
  between threads. `interaction_types.hpp` holds the design view's modes,
  keys and snap/orientation enums the views take. The operations are
  implemented by concern: `api.cpp` (I/O, properties and paths, netlist
  edits, undo), `input.cpp` (the mouse/key state machine, modes, rulers,
  Move, Resize, Delete), `selection.cpp` (hit candidates, click/drag
  select), `view_options.cpp` (`ViewRenderOptions` from handle state,
  pan/zoom/fit, layer and filter visibility), `settings.cpp` (settings JSON
  and its migration), `session.cpp` (the `.led` session JSON); helpers they
  share are in `api_internal.hpp` (`le::api_detail`). Object tokens (`layer:M1`, `net:u1/n3`, `shape:12`) resolve and format
  in `object_tokens.hpp` (`le::tokens`, generated per class), shared by the
  Tcl shim and `ReadView`/`WriteView::resolve_token`. A token below the
  current Schematic names an occurrence (`le::Occurrence`,
  `database/occurrence.hpp`: the Instances walked): resolving one sets
  `Lookup::occurrence`, and formatting names objects of Schematics on that
  walk by its path, so a command's results and a property table's
  references stay in the placement its input named (Schematics are
  shared per Design). Path searches from the current Schematic return
  one token per occurrence (`hierarchy::resolve_*_occurrences`). Edits go through
  `le::edit` (`edit_ops.hpp`/`edit_ops.cpp`): the generated
  create/update/delete per class (`generated/api/edit_ops_<n>.cpp`, `LE_API_SPLIT` files, with
  `<Type>Changes` in `edit_types.hpp`) and the shape ops, in native types
  with `std::expected` errors, validating, bumping the mutation version
  and recording undo; the caller holds the exclusive lock. Selection
  (`selection.cpp`), the open view and viewport (`view_options.cpp`),
  rulers (`input.cpp`), and file reads/writes and opening a view (`api.cpp`;
  they log what they report and return the error text too) are `le::edit`
  ops as well. Extensions reach them all through `le::ext::WriteView`.
  Its header-only helpers: `hit_test.hpp` (Placement, Row, Abstract-view
  and Layout-view hit-tests), `shape_ops.hpp` (the `shape_*` ops: resolve
  inputs, run the `Geometry` area op, store each result as a new Shape in
  the current Abstract/Layout's `free_shapes` unless `-parent` says
  otherwise - never written by `write_lef`/`write_def`), `placement_move.hpp`/`fin_grid.hpp` (Placement
  Move planning and snapping: SITE rows for CORE cells, fin grid,
  manufacturing grid), `shape_resize.hpp` (Resize handles and snapping;
  also how Move snaps paths/vias). `LeHandle` (`le_handle.hpp`, opaque
  outside the api module) owns one `Root`, `ViewLayerSet`,
  `ViewRenderPipeline`, `CommandHistory`, and all view/interaction state,
  grouped in private `view_`/`interaction_`/`selection_`/`settings_`
  structs behind its methods: current Abstract *or* Layout (mutually
  exclusive by convention), pan/scale, visibility/selectability, selection
  (`SelectedObject` = `std::variant<ShapePiece, RowId, PlacementId,
  RegionId, RenderedObject>`; a click on a `render=` class's shape selects
  its object whole), rulers, Move/Resize state, mode (`SELECT`/`EDIT`/`RULER`;
  only Select changes the selection). Renders and `ReadView`s take the
  handle's `shared_mutex` shared so the GUI stays live during a render;
  edits take it exclusive. Vias and via arrays are selectable pieces
  hit-tested in selection.cpp (their geometry comes from
  `pipelines/via_shapes.hpp`, which `core` can't depend on).
- `src/tcl/` — the Tcl surface: `le_api.i` (SWIG) wraps `le_tcl_shim` into
  `le_tcl.so` (every command, generated or hand-written, calls the C++
  views and keeps a failure's reason for `last_error_cmd`); `le_tcl_procs.tcl` parses `-flag value` syntax (`_parse_options`/
  `_require_options`, `-help` through `_return_usage_if_help`, shared by
  the hand-written and generated procs) and builds dicts/lists. Domain-verb command names, no visible handle, friendly ids
  (`terminal:IN0`, `shape:12`). Property reading, `get_<type>`,
  `create_<type>`, `update_<type>` and `delete_<type>` are generated for
  every readable class (see TCL codegen). `le_repl_eval` is the bracket
  point that makes a typed command undoable and recallable. `le_shell.cpp`
  is the shell: a linenoise console (fetched, BSD-licensed) on a spawned
  thread polling for GUI-queued commands, the GUI loop on the
  main thread (where GLFW wants it), one shared `LeHandle` injected
  via `set_session_handle`.
- `src/gui/` — the Dear ImGui GUI (`le_gui.cpp`, `gui_provider.*`,
  `panels.*`, `components/`). `GuiProvider` is its only contact with the session
  (C++ views; `le_gui.cpp`'s render thread uses `Renderer`, its show/close
  polling `SessionRequests`): `refresh()` reads each frame's state under one
  `ReadView`. Every dockable panel but the design view, core and extension, is a
  `Panel` on one `PanelList` (`make_panels`): drawn with a close button,
  toggled from the main menu bar's Window menu, its open state saved in
  `window_layout.ini`. The File menu opens and saves `.led` files
  (`components/file_dialog.*`, shared with the Settings panel;
  `components/design_saver.*` for Save/Save As and the overwrite question,
  also used by the exit dialog). Icons are `le::Icon`, vector paths that
  `scripts/generate_icons.py` builds from `assets/icons/cad-icons-hairline.svg`
  into `generated/gui/icons.hpp`, drawn by `components/icon.hpp`; a new
  icon is a new `<symbol>` in that sheet. `panels.*` and the extension GUI SDK run headless
  (`gui_tests`).
  Rendering runs on a background thread woken by
  `Renderer::wait_until_needed`; panels read under the shared lock so they
  never block on a render. Actions that should appear in command history
  (layer visibility, hierarchy depth, ...) are queued as Tcl commands
  (`SessionRequests::enqueue_tcl_command`) for le_shell's console thread to run. Settings
  persist to `~/.layout_engine/settings.json` (loaded in interactive mode
  only; format versioned by `kSettingsVersion` in settings.cpp, with a
  migration step and a golden file in `src/api/tests/fixtures/settings/`
  per version), the dock layout to `~/.layout_engine/window_layout.ini`. No
  automated coverage of the render/input loop itself.
- `src/extension/` — the extension SDK header, `le/extension.hpp`
  (`le::ext::Registry`, `ExtensionContext` with `read()`/`write()`/
  `write(label)`/`transaction()`/`data<T>()`/`current_<type>()`; the views
  are `api/views.hpp`'s, aliased
  into `le::ext`: `WriteView`'s undoable
  `create_/update_/delete_<type>`, the views' `shape_*` ops, selection,
  view, ruler and file members over `le::edit`, and micron helpers (`units()`, `build_shape`); implemented in `src/api/extension.cpp` and `views.cpp`),
  versioned by `LE_EXTENSION_API_VERSION`. Mutation listeners
  (`Registry::add_mutation_listener`) get Root's change-log entries from
  `dispatch_mutation_listeners` (`extension.cpp`), which `HandleWriteLock`
  and `WriteView` call after releasing the lock (deferred to the end of a
  typed command). It reopens the step that made the changes
  (`CommandHistory::resume_last`), so a listener's edits undo with them,
  and flags an undo's or redo's changes `MutationEvent::replay`. `cmake/le_extensions.cmake`
  builds each directory in `LE_EXTENSION_DIRS` (its `le_extension.toml`
  checked and ordered by `codegen/codegen/extension_manifest.py`, its
  `le_extension.cmake` calling `le_add_extension()`) into the
  `le_extensions` library with a generated `register_all()`, called by
  `le_shell` and the `le_tcl` module. Extension state lives on `LeHandle`
  (`data<T>()`), never in globals: `le_shell` and `le_tcl` each link their
  own copy. Tcl commands: an extension's `TCL_SWIG`/`TCL_SOURCES`
  (`le/extension_tcl.hpp`, `tcl_session()`) build into `le_tcl` through a
  generated `le_api_extensions.i`; its `tcl_procs` are listed in
  `extensions.json` (build tree, and the bundle's `ext/<name>/` copy),
  which `le_shell` (`-extensions`/`LE_EXTENSIONS_PATH`,
  `src/tcl/extension_index.hpp`) checks and sources after the core procs;
  `tcl_tests` run through `le_shell` as ctests. GUI: an extension's
  `GUI_SOURCES` (`le/extension_gui.hpp`: `GuiRegistry` - windows, menu
  items, toolbar buttons, shortcuts, fonts, Settings panel sections -
  and `ExtGuiContext`) build into `le_shell` only through a generated
  `register_all_gui()`. Computed properties: `Registry::add_property<IdT>` (`api/computed_properties.hpp`,
  a table per `ObjectId` alternative in api.cpp) are appended by
  `object_properties`/`object_property_path` and compared by `-filter`
  (`FilterExpr::computed`, set in validation; `api_detail::ComputedLeaves`),
  under the caller's lock through a borrowed `ReadView`. Modes: `Registry::add_mode` names one
  (`InteractionMode::EXTENSION` plus `LeHandle`'s extension mode name, Tcl
  `set_mode`), `GuiRegistry::add_mode` gives it a button and mouse
  handlers (`panels.cpp`'s `ExtensionModeInput`, fed by `le_gui.cpp`, which
  then leaves the left button alone). Icons are `le::ext::IconRef`
  (`le/extension_icon.hpp`): a built-in `le::Icon` or one of an
  extension's `GUI_ICONS` sheet, generated by `generate_icons.py
  --namespace`. Settings sections (`Registry::add_settings`) are
  saved as `settings.json`'s `"extensions"`. Database classes: an extension's `schema_ext.py` (`VERSION`,
  `extend(schema)`) is merged in by codegen (`--extension <dir>`,
  `codegen/codegen/extension_schema.py`): prefixed class names, classes it
  doesn't own read-only, parents' child lists synthesized. Its classes stay
  out of the core descriptor (its own descriptor and `schema_history/`), and
  `.led` files list the extensions they hold objects of (SCHM
  `"extensions"`), refusing a missing or newer one on load. Its migrations
  (`Migration(extension=, depends_on_core=)`, drafted with
  `--target makemigration --migrate-extension <name>`) may only change its
  own classes and merge into one generated table, each right after the
  core migration it depends on. `examples/extensions/hello_ext` is the
  SDK's regression bed (every feature, its schema history, migrations and
  golden files); `examples/templates/` holds `le new-extension`'s templates
  (`empty`, `full` with every feature explained, `command` (C++ Tcl
  commands, no schema), `tcl`), each a real extension with placeholder
  names (`blank_ext`, `demo_ext`, `tally_ext`, `script_ext`);
  `examples/extensions/parallel_ext` checks `le::tbb` (oneTBB for
  extensions, capped by `set_max_concurrency`) and `GUI_SOURCES`/`GUI_ICONS` and `parallel_client_ext`
  a dependency's C++ API (`le_add_extension` links each `[dependencies]`
  extension's `<dep>_core`), in a source build and the prebuilt SDK's
  smoke test. CI builds and tests all seven. `docs/EXTENSION_SDK.md` is the authors' reference and the
  API changelog - update it with any change to the SDK. The prebuilt SDK
  (`cmake/le_sdk.cmake`: `le_sdk` target, `sdk` install component, a
  tree without extensions) builds schema-less extensions without compiling
  Layout Engine: the engine as two merged static archives (engine plus
  le_tcl_shim.cpp; GUI plus le_shell.cpp), headers, and
  `LayoutEngineConfig.cmake` (`cmake/LayoutEngineConfig.cmake.in`), which
  reuses `cmake/le_extension_manifests.cmake`/`le_extensions.cmake` (hence
  their `LE_VERSION`/`LE_CODEGEN_DIR`/`LE_GUI_TARGET` inputs), runs SWIG
  over `le_api.i` again and relinks `le_shell`/`le_tcl.so`. It refuses a
  different compiler major version or string ABI.
- `tools/le/` — `le`, the package manager (stdlib-only Python 3.11+,
  `tools/le/bin/le`): a project's `le_project.toml`/`le_project.lock`,
  GitHub (SSH-signed tags/commits checked against `[trust]`, tag or
  `version` range) and path sources. Script-only projects run a signed
  release bundle (`releases.py`, cached); a release's compiled extensions
  without a schema build against its signed prebuilt SDK (`.le/sdk`,
  `build.build_with_sdk`), falling back to source without one; others
  build from source into
  `.le/` as a generated `add_subdirectory` superbuild, with the host's
  compilers or, with `[build] toolchain = true` (`le toolchain`,
  `toolchain.py`), inside the conda-forge environment from `toolchain/`,
  made by a pinned pixi and shared per lock. Signatures are checked with
  `ssh-keygen -Y` (OpenSSH 8.1+): the host's, else conda-forge's OpenSSH
  that `openssh.py` makes the same way. Authoring (`authoring.py`):
  `new-extension --template empty|full|command|tcl` copies one of
  `examples/templates/`, renaming every identifier derived from the
  template's name and prefix, with a `LICENSE` only if `--license` names one
  (`licenses.py`, texts in `examples/templates/licenses/`), `test`, `makemigration`, and `check`
  (parses `db_info` from the project's `le_shell`). Every new extension
  also gets `AGENTS.md`/`CLAUDE.md` (`agents.py`) from
  `examples/templates/AGENTS.md.in`/`CLAUDE.md.in` (`.in`, so they aren't
  this repo's agent instructions), one guide to the whole SDK for every
  template - keep it current with the SDK; `le install` rewrites its
  marked SDK section in path extensions for the project's Layout Engine
  version, and `le agents` writes or refreshes it on demand. Reuses
  `codegen/codegen/extension_manifest.py`. `-DLE_BUILD_LE_BINARY=ON`
  freezes it with PyInstaller into the bundle (the release build does);
  `tools/le/build_wheel.py` makes its pip wheel, a release asset, carrying
  that data in `le/_data` (`install.py`'s `_PACKAGED`).
  Usage in `tools/le/README.md`; unit tests run under ctest, the
  end-to-end build with `-DLE_TEST_PACKAGE_MANAGER=ON`.
- `src/lefdef/` — vendored Si2 LEF/DEF 6.0.62-p004 parser source, built by
  its own Makefiles via `ExternalProject_Add` (`lef_lib`/`def_lib`). Never
  hand-edit.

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
  SHAPE, shielded net): 16-byte int32
  Manhattan segments (a `continues` flag keeps multi-point paths, a
  width index the non-default widths) and vias referencing a `Via`/
  `LayoutVia`. What a Wire can't hold (diagonal or out-of-range
  segments, via arrays, unknown via names, RECTs, POLYGONs) stays in a
  route Shape on that layer with the same status/SHAPE fields.
  Everything that edits or hit-tests geometry reads a Wire as
  `wire_to_shape`'s Shape (path i, via i, and its status/SHAPE) and
  stores edits back with `shape_to_wire`; selection pieces, chunk sources and shape-op inputs
  carry a Shape or a Wire.
- DEF values are already in database units; `DEFReader` rescales them
  (`unit_scale_`) when the file's UNITS disagree with the Technology's.
  NONDEFAULTRULES LAYER WIDTH/SPACING/... are real microns (the vendored
  int accessors truncate them).
- PINS geometry is stored in design coordinates: `DEFReader` applies
  `Geometry::pin_transform`, `DEFWriter` inverts it.
- `Shape.layer` and `Placement.reference_design` are resolved references:
  the tech LEF must be read before a DEF using its layers, and cells
  before the DEF placing them. A Shape with no physical layer
  (boundary, diearea, placement blockage) sets `Shape.purpose` instead.

## Database codegen

`codegen/` is this project's fork of
[cmg](https://github.com/johndru-astrophysics/cmg) (INDEXED_POOLS export
style). `codegen/codegen/schema.py`'s `Klass`/`Field` are the model and
its derived queries; `codegen/codegen/emitters/` holds the code emitted
from it (`le::edit` ops, `Root::update_<type>`, the Tcl shim's native
create/update bodies, the Tcl procs), which
templates call as `emit.<module>.<function>(klass)`, each with unit tests
in `codegen/tests/test_emitters.py`. Every `Klass` in `schema.py`
becomes an `XxxData` struct, an `XxxId` `{index, generation}` handle,
and a generational
`Pool<XxxData, XxxId>`. `Root` (generated `root.hpp`) owns every pool and
index and exposes `create_x`/`get_x`/`update_x`/`delete_x` per class.
Only its trivial members and templates are inline: the rest compile once,
in `root.cpp` and `LE_ROOT_SPLIT` `root_<n>.cpp` files (`--split`), each
class's in one, since every translation unit includes `root.hpp`.
`update_x` is the only way a pooled field changes after creation (each
parameter is `std::optional`: present means apply). A `Klass` is pooled
unless `has_pool=False` (an embedded value type like `Point`/`Rect`).

- `Field.unique_per_parent` (with `index=True`) makes `create_x` fail on a
  sibling name clash (e.g. `Terminal.name` within its Abstract).
- `Klass.create_check`/`update_check` name hand-written `le::edit`
  functions (`api/edit_ops.hpp`, given the `Root`) the generated
  `create_<type>`/`update_<type>` edit ops call before changing anything,
  so Tcl, the GUI and extensions share one rule (e.g. Placement's
  `check_placement_update`: a FIXED/COVER placement keeps its location and
  orientation until unlocked; Instance's checks refuse a recursive
  hierarchy).
- A class pair may have several parent/`is_child` relationships;
  `Klass.link()` pairs each `is_child` field with the parent field whose
  `parent=` names it.
- `Field.owner=True` parent fields (Shape's nine owners) share one stored
  `owner` member (`ShapeOwner`: which field is set plus the parent's id),
  so at most one is set. Read them with accessors (`shape.route()`), build
  one with `ShapeOwner::route(id)`, and move a Shape with
  `Root::set_shape_owner`; Tcl flags and filter hops keep the field names.
  Tcl keeps a flag per owner. An extension
  class owning Shapes (`owner=True` on its child list) gets a synthesized
  owner option, which just adds a kind.
- Physical quantity types (`time`, `capacitance`, `resistance`,
  `voltage`, `current`, `power`, `frequency`; `UNIT_TYPES`) are SI
  doubles tagged `PropertyValue::Unit::TIME`...; the Tcl shim converts
  from, and `object_properties`/`-filter` (`FilterUnits`) to, the
  session's `UserUnits` (`LeHandle::user_units`, `api/user_units.hpp`,
  Tcl `set_user_units`/`report_units`). Pooled classes only
  (`UnitFieldsRule`); a list (or `shared_array`) of one converts each
  element, its property a Tcl list tagged with the unit.
- `Klass.undoable=False` keeps a class's edits out of undo history
  (validated and logged, never recorded; `UndoableParentsRule`);
  `tcl_create`/`tcl_update`/`tcl_delete=False` drop a generated Tcl command;
  `Field.read_only` drops its `update_<type>` flag; `Klass.delete_check`
  joins create/update_check, and an extension's class also runs checks
  registered at run time (`api/edit_checks.hpp`,
  `Registry::add_create_check`...). Every class gets
  `create_<type>_batch` (`edit_ops.cpp`'s `create_batch`): all or nothing,
  one `ChangeOp::BULK` change-log entry, one undo step (`BatchCreateCommand`).
- `Field.inverse="name"` on a plain, single reference adds a derived list
  to the referenced class (`Pin.net` -> `Net.pins`, `Port.net` ->
  `Net.ports`, `Placement.instance` -> `Instance.placements`,
  `Instance.reference_design` -> `Design.instances`;
  `Root::get_net_pins(id)`): an is_child list that owns nothing
  (`Field.is_inverse()`, left out of `owned_child_list_fields()`'s
  cascades and scopes, and of the descriptor), unordered with O(1)
  removal (`Index::<source>_<field>_slot`), maintained by the source
  class's index ops, rebuilt on load. A deleted target keeps the objects
  still naming it. Change such a field only through `update_<type>`
  (`InverseFieldsRule`).
- `Field.shared_array=True` (a list of float/double/unsigned int/dbu or a
  physical quantity)
  stores a `SharedArray<T>` (generated `shared_array.hpp`: one pointer,
  immutable, atomically reference-counted), stored in files as a list
  (`codec.hpp` reads it through a `std::vector`); `SharedArrayFieldsRule`.
- `Klass.persistent=False` keeps a class (and the embedded structs/enums
  only it uses, marked the same) out of the native format and the schema
  fingerprint, so changing it needs no version bump or migration; a
  persistent class can't store one (`PersistentFieldsRule`).
  `ReportTable` is one: check results, never saved by `write_db`.
- `Root` keeps a change log (`change_log()`, a fixed ring): every
  generated create/update/delete records the object and its owner(s), so
  consumers update incrementally. An edit through a mutable `get_x()`
  pointer is invisible to it - call `note_<klass>_changed(id)`. Bulk
  operations (every read and `link`) saturate it, meaning "everything
  changed".

CMake runs the in-tree codegen (`le_codegen` target) whenever `schema.py`,
its history, its migrations or `codegen/` change, writing into
`<build>/generated/database`, `generated/api` and `generated/tcl` (named
after the `src/` modules that include them, as `"generated/<module>/..."`).
Nothing is generated into the source tree.

To change the schema: edit `src/database/schema.py`, bump `Schema.version`
for a real shape change, and rebuild (the `regen-database` skill has the
details). codegen fingerprints the schema and compares it with
`src/database/schema_history/`, failing the build on a change without a
bump; a new version needs its snapshot (written by the build), a migration
(`src/database/migrations/`, drafted by `--target makemigration`) and golden
files (`src/io/tests/golden/<version>/`), all committed together. Never
re-baseline: users have saved `.led` files, so every change migrates, and an
earlier version's snapshot, migration and golden files are never deleted or
regenerated (plans/NATIVE_FILE_FORMAT_RESEARCH.md §4.1).

## TCL codegen

A separate target (`codegen --target tcl`, the `regen-tcl` skill), also run
by the build, generating `<build>/generated/api/` and
`<build>/generated/tcl/`. Every
readable `Klass` gets a property table, friendly-id resolution, `is_child`
enumeration, `get_<type>`, and `create_<type>`/`update_<type>`/
`delete_<type>`. `get_<type>` is C++ first (`le::edit::get_<plural>` and
`ReadView::get_<plural>` over a `<Type>Query`, `search_<n>.cpp`, under
the shared lock). `le::ObjectId` (`edit_types.hpp`) is a variant of every
readable class's id, in schema order (`object_dispatch.inc`'s
`kObjectKinds` names each).

- `Klass.tcl_category` puts a class's generated commands in that section
  of the command reference (`docs/TCL_COMMANDS.md`: Technology, Abstract,
  Layout, Schematic, GUI, Settings, General); hand-written commands get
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
- Every create field needs an `example` (a scalar, an enum value's name, a
  dict of an embedded struct's fields, or one list element), differing
  from the value it has when left out; codegen fails without one
  (`codegen/codegen/edit_op_tests.py`). From them it generates
  `GeneratedEditOps` tests (`generated/api/edit_ops_generated_test_<n>.cpp`
  in `backend_tests`; an extension's in `<name>_generated_tests`): per
  class create/delete/undo/redo, and per field update/undo/redo.

## Build

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j4
ctest --test-dir build --output-on-failure
```

A Release tree, `build_release`, is built on demand for benchmarks and
performance testing - don't rebuild it after every change. Tracy
instrumentation is on only in a `-DCMAKE_BUILD_TYPE=Profile` tree (Release
plus `-g`) unless `LE_ENABLE_TRACY` says otherwise. See the
`build-test` skill and `docs/BUILD.md` (the rootless conda-forge
toolchain, `toolchain/pixi.toml`/`pixi.lock`, which `le toolchain` also
uses). Docker: `docker compose run --rm
ci` (`Dockerfile.linux-ci`). GitHub CI (`.github/workflows/ci.yml`) runs it
through `scripts/ci_docker_run.sh` (a cached ccache, 3 jobs) in two tiers:
every PR gets the GCC Debug build and tests (and `le-integration` when a
change can affect `le`); Clang, the Release build and `le-toolchain` run
nightly, on demand, on a PR labelled `full-ci`, and from `release.yml`
before a tag is released. Releases come from `Dockerfile.linux-release`,
which packages the `bundle` install component (`cmake --install <build>
--component bundle --prefix <dir>`: a flat, relocatable directory whose own
files win over a build tree's - `find_resource` looks beside the executable
first). Its `le_shell` is a launcher (`src/tcl/le_shell_launcher.sh`) for
`le_shell.bin`, taking each library in `runtime/<soname>/`
(`cmake/bundle_runtime.cmake`) only when the host lacks it or has an older
C++ runtime. Releases are signed `vX.Y.Z` tags matching `project(... VERSION)`;
`docs/RELEASING.md` covers the release key and the steps.

Dependencies: Python >= 3.11 with codegen's packages (`pip install
./codegen`; pass `-DPython3_EXECUTABLE=...` to pick the interpreter);
spdlog/fmt/Boost (headers) via `find_package` with
`FetchContent` fallbacks; oneTBB required; Blend2D, slang, Dear ImGui,
GLFW (fallback), GoogleTest/Benchmark and others via `FetchContent`.

Gotchas:
- Layout Engine must stay embeddable with `add_subdirectory`: users add
  extensions only through `le` projects, which build that way (so
  `le-integration` covers it). Use `PROJECT_SOURCE_DIR`/
  `PROJECT_BINARY_DIR`, never `CMAKE_SOURCE_DIR`/`CMAKE_BINARY_DIR`.
- The vendored LEF/DEF Makefiles race under a parallel jobserver; the
  `ExternalProject_Add` steps force `make -j1` with `MAKEFLAGS` unset.
- They build in-source (`src/lefdef/{lef,def}/`) and trust timestamps, so
  stale objects from another toolchain (or a missing `include/` beside old
  `.o` files) break the build - delete the lefdef build output the way
  `Dockerfile.linux-ci`'s CMD does.
- `ENABLE_COVERAGE` is a cached option and forces `-O0`; pass
  `-DENABLE_COVERAGE=OFF` explicitly (or use a fresh tree) for real
  numbers.

Saved (cached) values: the ones object properties read (Tcl's property table,
the Schematics' Instance paths, connectivity) call `le::saved_values::check`
(`src/core/saved_value_check.hpp`) where they're returned; the render stages',
flightlines' and GUI lists' don't yet. In Debug builds with
`LE_CHECK_SAVED_VALUES` set, as ctest sets it, that recomputes the value and
aborts if the saved one is stale; Release builds compile it out. Add the call
with any new cache. Keep a value saved outside its LeHandle (a static, say)
by `Root::serial()` and `mutation_version()`, never by the Root's address.
`src/tcl/tests/random_edits_test.cpp` (`random_edits_tests`) runs seeded
random edits, undo, extension state changes and reloads with it on.

Sanitizers: `-DLE_SANITIZER=thread|address|undefined` (e.g. a `build_tsan`
tree); a thread tree builds oneTBB from source with TSan, since an
uninstrumented libtbb makes every flow-graph hand-off a false race.

Compilers: GCC 13+ or Clang 19+ (CI builds and tests both).

Coverage: a Clang tree with `-DENABLE_COVERAGE=ON` (plus `LLVM_PROFDATA_EXE`/
`LLVM_COV_EXE` if they aren't on PATH) instruments every first-party target;
`cmake --build build_cov --target coverage` runs the whole ctest suite and
reports over every binary, generated code included (`build_cov/coverage/`).
`coverage-python` runs codegen's and le's unit tests under coverage.py
(`LE_COVERAGE_PYTHON`). CI's nightly `coverage` job reports both
(`scripts/coverage_summary.py` writes its table), with no minimum.

Benchmarks (Release builds only): `pipeline_benchmarks` (per-stage, over
the `aes_scaling_*` tiling fixture in `test_data/`), `pipeline_stage_benchmark`
(+ `scripts/pipeline_stage_benchmark.py`), `resolver_profile`
(+ `scripts/resolver_profile.py`), `selection_profile`,
`native_format_profile`, `spatial_index_benchmark`; tools
`generate_tiled_design` and `lef_roundtrip_diff`. Use
`--benchmark_repetitions=5 --benchmark_report_aggregates_only=true` when
comparing. Results history: `plans/BENCHMARKS.md`,
`plans/PIPELINE_REFACTOR_BENCHMARK_RESULTS.md`.

## Known gaps

- Layout view: Blockage/Region own shapes aren't hit-tested yet;
  selection into instanced content is whole-placement only.
- Free-standing shapes (`free_shapes`) aren't selectable.
- Some tests are skipped with `GTEST_SKIP` pending root cause (see each
  skip's comment).

## Conventions

- Everything lives in `namespace le`.
- Every target `CMakeLists.txt` defines (and every extension's) compiles
  with `LE_COMPILE_OPTIONS` (`-Werror=return-type`); fetched dependencies
  and `imgui_lib` don't.
- Doxygen-style `/// @brief` one-liners on public methods.
- No exceptions for expected-missing-data paths - pool lookups return
  nullable pointers (`get(id)` -> `T*`) or `std::optional`/`std::expected`.

## Comments

Comments describe how the code works now and why it is this way. They are
not a changelog.

- Write in the present tense: invariants, non-obvious constraints, units,
  ownership, gotchas. If the code already says it, don't comment.
- No tracker references — no item numbers, `E1`-style IDs, "Phase N", or
  `.md` files cited as justification. A reader shouldn't need another
  document to understand a comment.
- No discovery stories ("confirmed by hitting…", "originally…", "used to…",
  "now-deleted…"). Keep the lesson as a one-line reason; drop the story.
- When behaviour changes, update or delete the comments that describe it.
- Why something changed belongs in the commit message and its GitHub issue
  (`Fixes #N`), not in the code.

## Work tracking

Bugs and features are GitHub issues (`gh issue list`, `gh issue view N`).
Long-lived designs and research live in `plans/`.

Code changes for an issue go on their own branch, never straight onto
`main`:

- Branch from an up-to-date `main`, named `<issue>-<short-slug>` (e.g.
  `2-port-marker-one-piece`).
- Commit messages explain the *why*; the commit that completes the issue
  ends with `Fixes #N`.
- When the work is done and tests pass, push the branch and open a PR
  with `gh pr create`, referencing the issue. Merging is the user's call.
