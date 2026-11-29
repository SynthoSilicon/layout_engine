# Code review: Layout Engine

Commit `44f4401` (main, 2026-10-25), reviewed against `plans/CODE_REVIEW.md`'s
six questions. No code was changed.

## Method and limits

- **Read**: every hand-written module. Smaller files were read in full
  (database helpers, geometry, core, editing, native format, `tbb_core`,
  `view_render_pipeline`, the extension SDK, `le_handle` locking).
  The large ones were read by structure and risk area rather than line by
  line: `lef_writer`, `def_writer`, `hierarchy_resolver_stage`, `rasterize`,
  `api.cpp`, `le_gui.cpp`, `le_tcl_procs.tcl`, `codegen/schema.py`.
  Generated code was reviewed through samples and the codegen templates
  behind them.
- **Verified by running** (debug `build/le_shell`, scratch inputs): every
  finding marked **[reproduced]**. Findings marked **[read]** come from
  reading the code only.
- **Coverage**: a separate GCC `--coverage` tree ran the full ctest suite
  (1,205 tests, all passing). gcov lines were merged across translation
  units. Python was measured with `coverage.py` over the `unittest`
  suites. Tcl procs could not be measured.
- **Function sizes and lock calls** were checked with small scripts. They
  are approximate.

## Scorecard

| Module | Q1 purpose / API | Q2 coupling | Q3 SRP / DRY | Q4 leaks / deadlocks / crashes | Q5 line coverage | Q6 comments |
|---|---|---|---|---|---|---|
| database (hand-written) | Good | Low | Mostly | **Crash**: unguarded recursion in `link`/rename | 89.5% | Stale refs, plan citations |
| database (generated `Root`) | Good, but 90 unused setters | n/a | Setters duplicate `update_` logic | **Non-atomic `update_`** | 51.0% | Template docs false / history |
| geometry | Partial: 2k-line `Geometry` class; `shape_ops` edits the DB | Low | God class; 3 transform variants | `bad_alloc` on huge ITERATE | 92.7% | 2 misplaced, 1 stale |
| core | Good | Low | Hand-copied enum lists | OK | 94.3% | OK |
| editing | Good | Low | Good | **Undo/redo corrupts parents**; unbounded history | 98.9% | Stale refs |
| io | Good (native format is the best code here) | Low | 547- and 719-line functions; LEF/DEF duplication | **Data loss, orphans, partial loads, abort** | 85.9% | Discovery stories |
| pipelines | Good | Low | Dead `FanInCollectStage`; benchmark code on hot path | **Concurrent `run()` race / use-after-free** | 88.4% | Stale (Skia, thread default) |
| api | No: an application controller, not a shim | Hub (expected) | 6.8k-line TU | **Render race, string lifetimes, no exception barrier** | 88.1% | Wrong concurrency claims |
| extension | Good, but exposes the whole `Root` | api ↔ extension cycle | Good | Raw `root()` edits bypass undo | 94.7% | OK |
| tcl | Good | Low | 71 hand-rolled flag loops | Renders from console thread | 80.6% (C++); Tcl not measured | macOS refs |
| gui | Good (`GuiProvider` is its only C API contact) | Low | 811-line `open_and_run_window` | Dangling C API strings | 43.5% | macOS refs |
| codegen | Partial: schema model and code emitter in one class | Low | `Klass` 2,138 lines / 80 methods | n/a | 80% (stmts + branches) | History, "decision 6" |
| tools/le | Good | Low | Good | Signature checks sound | 88% (stmts + branches) | OK |

**Short answers:** (1) mostly yes, except `api` and `geometry`;
(2) yes, the module graph is a clean layered DAG; (3) not consistently;
(4) **no**: leaks are essentially absent, but there are confirmed crashes
and data races; (5) **no**: no module reaches 99%;
(6) mostly, with a long tail of stale or misplaced comments.

---

## Top findings (most severe first)

1. **Two threads can run the render pipeline at once.** [read]
   `le_render_pixel_buffer` (`src/api/api.cpp:6627`) runs
   `ViewRenderPipeline::run` under a *shared* lock. Its callers are:
   - the GUI render thread (`src/gui/le_gui.cpp:552`);
   - the Tcl console thread, via `dump_png`, `viewport_width` and
     `viewport_height` (`src/tcl/le_tcl_shim.cpp:625,630,703`).

   Two concurrent `run()` calls race on every stage's `last_options_`,
   `last_result_` and `version_` (`would_recompute` reads while `execute`
   writes). They also race on `compose_result_` and the rasterizer
   caches. Separately, the GUI `memcpy`s `buffer.data` after the lock is
   released, while the other thread's run can free that frame (a
   use-after-free). Three comments assert the opposite:
   `src/api/le_handle.hpp:191`, `src/gui/le_gui.cpp:1580` and
   `src/api/api.cpp:6631`.

2. **C API string pointers outlive their storage.** [read]
   `api.hpp:62,85,103` documents `LeLibraryInfo::name` and similar fields
   as "owned by the handle's Root, valid until the handle is destroyed".
   They are `c_str()` pointers into strings inside pool slots, so any of
   these invalidates them:
   - a rename;
   - a delete followed by slot reuse;
   - pool growth (vector reallocation moves short, inline-stored strings).

   They are also read after the shared lock is released.
   `library_browser.cpp:135` keeps `library.name`, calls
   `library_design_at` several more times, then uses the pointer at
   line 173. A `read_lef` on the console thread in between leaves it
   dangling.

3. **Undo/redo across two commands corrupts parent links.** [reproduced]
   Repro: `create_library -name L2`;
   `create_design -library library:L2 -name D`; `undo`; `undo`; `redo`;
   `redo`. Result: `get_designs -of library:L2` is empty, and the design
   is listed as `design:/D` (its library id is dangling).
   Cause: `IdCell` repointing only works within one `Transaction`
   (`src/editing/transaction.hpp:22` admits this). Any redo of an object
   whose parent was re-created by an earlier redo is affected.

4. **Generated `update_<type>` is not atomic.** [reproduced]
   Repro: `update_placement $p -layout $l2 -name q`. It reports "a
   sibling Placement with this name already exists", yet `p` has moved
   from L1 to L2, and `undo` returns 0.
   `Root::update_<type>` applies the reparent (and the other fields before
   the name) and only then checks the rename. On failure the edit op:
   - reports failure;
   - doesn't bump `mutation_version`;
   - doesn't log a change, so the render stays stale;
   - records no undo.

   The source is codegen `schema.py:1837` (`update_root_body`); its
   docstring defers to an external "decision 6".

5. **`link` overflows the stack on recursive instantiation.** [reproduced]
   Repro: `read_verilog -rtl` of `module a; b u_b; endmodule` and
   `module b; a u_a; endmodule`, then `create_layout -design design:a`
   and `link`. Result: SIGSEGV.
   `create_default_placements` (`schematic_layout_linker.hpp:146`) and
   `rename_descendants` (`rename_propagation.hpp:113`) recurse with no
   visited set. `link_unresolved_instances` creates the cycle without
   checking; `collect_descendant_schematics` does guard against it.

6. **DEF: a net in both SPECIALNETS and NETS loses its NETS routing.** [reproduced]
   This is normal for power nets. Route names are unique per Layout, so
   `create_route` returns an invalid id (`def_reader.cpp:1069`, not
   checked). The wires and shapes are created under that invalid route.
   `read_def` returns 0 with no message, and `write_def` omits the NETS
   section. Duplicate COMPONENTs are likewise dropped silently
   (`def_reader.cpp:697`).

7. **LEF: a duplicate PIN in a MACRO leaves unreachable objects.** [reproduced]
   `create_terminal` is unchecked (`lef_reader.cpp:1745`). The second
   PIN's ports, shapes and antenna models are created under an invalid
   terminal id. They are unreachable but still saved to `.led`. No
   message is emitted.

8. **No exception barrier at the C boundary.** [reproduced]
   `api.cpp` has zero `catch` blocks, `api.hpp` is `extern "C"`, and the
   SWIG `.i` has no `%exception`. Repro: a LEF pin named
   `A[99999999999]` followed by `read_verilog -netlist` aborts the
   process: `std::out_of_range` from `std::stoi`
   (`verilog_stub_writer.hpp:79`). Other paths that can reach
   `terminate`:
   - `bad_alloc` from LEF `DO 1000000 BY 1000000`
     (`geometry.hpp:1230` reserves up to 1e12 elements);
   - nlohmann type errors in `apply_session_json` on a crafted `.led`;
   - exceptions from reader callbacks, which `lef_reader.cpp`'s own
     comment admits can propagate.

9. **Failed reads leave partial data.** [read]
   `read_lef` returns an error *after* loading in three cases:
   - parse error (return 2, `lef_reader.cpp:179`);
   - VERSION < 5.4 (return 4, `lef_reader.cpp:198`), where the whole
     file is already loaded;
   - missing DATABASE MICRONS (return 3, `lef_reader.cpp:215`), where
     wrongly scaled geometry is already stored.

   A MACRO whose Design already has an Abstract aborts the parse midway
   (`lef_reader.cpp:1482`). There is no rollback, and the tests assert
   only return codes.

10. **Rename propagation is wrong for real netlists.** [read]
    - `build_reverse_maps` keeps one Placement per InstanceId
      (`rename_propagation.hpp:69`). A module instantiated twice
      (`u1/x`, `u2/x`, both linked to `x`) gets only one renamed.
    - Paths are rebuilt from `split_path`'s *unescaped* segments, joined
      with a plain `/` (`:190-199`). So `top/blk\[0\]/u` becomes
      `top/blk[0]/u_new`, and an escaped `\/` becomes a real separator.
      `escape_segment` exists but isn't used.

11. **`load_native` can fail after replacing the database.** [read]
    The session is decoded after `root.replace_contents_from`
    (`native_format.cpp:1036` vs `:1043`). A mistyped `SESS` entry throws
    `json::type_error`, which is caught and reported as an error, but the
    database has already been replaced. This breaks the header's
    "root left exactly as it was" promise. `le_read_db` then returns
    without clearing undo or selection.

12. **Unlocked reads of the command history.** [read]
    `le_can_undo`, `le_can_redo`, `le_command_history_count` and
    `le_command_history_at` (`api.cpp:4197-4216`) read
    `CommandHistory` vectors with no lock. GUI edits append to them on
    another thread, and `le_command_history_at` returns a `c_str()` into
    a vector that may reallocate.

13. **The filter parser swallows lexer errors.** [reproduced]
    `-filter {(.name == M1) "oops}` is accepted and returns `layer:M1`
    (`filter.hpp:345-353`). `fail_if_lexer_errored` (`:291`) is dead
    code. Also, a `-filter` syntax error only logs: the Tcl command still
    returns normally, so scripts can't detect it.

---

## Q1: Does each module have a self-contained purpose and a clear API?

- **database**: yes. `Root` is the single public type, and hand-written
  helpers sit beside it. But:
  - all 90 generated `set_<klass>_<field>` setters, including
    `set_shape_owner`, have no callers outside database tests;
  - `pool_<x>()` is "native format only" but public (one benchmark uses
    it);
  - `Pool::size()` / `get_<x>_size()` count dead slots.
- **geometry**: the purpose is blurred. `Geometry` (1,959 lines, static)
  holds:
  - transforms;
  - hit-testing;
  - label placement (a render concern);
  - iterate expansion;
  - area booleans.

  `shape_ops.hpp` creates Shapes and writes fields in `Root`, which is
  editing logic living in geometry. `row_geometry.hpp` hit-tests rows
  while every other hit-test is in `api/hit_test.hpp`.
- **core, editing, extension, tools/le**: clear and small. The extension
  SDK's surface, however, is the whole generated database (mutable
  `Root&`, `Pool`, `CompactVector`), so every schema change is an SDK
  change.
- **io**: clear per format. `native_format` + `codec` + `byte_io` is the
  cleanest module in the repo. The `messages()` vectors, and the
  thread-local bridging built to fill them, are read only by tests and
  benchmarks; production relies on spdlog.
- **pipelines**: clear stage boundaries. But:
  - the TBB flow graph is a strict linear chain of `serial` nodes with no
    stage-internal parallelism, so it adds only scheduling cost (the
    code's own comments measure 300–600 ms per no-op pass, which forced
    `would_recompute` at `view_render_pipeline.hpp:147`);
  - `FanInCollectStage` (`tbb_core.hpp:361`, about 110 lines) is unused;
  - the user-facing "max concurrency" setting caps TBB
    (`api.cpp:812`), but rendering's threads are Blend2D's
    `thread_count_ = 8` (`rasterize_blend2d_stage.hpp:1197`), never set
    outside a benchmark.
- **api**: not the "shim" CLAUDE.md describes. `api.cpp` is 6,799 lines
  plus about 20k lines of generated `.inc` in one TU, and it holds:
  - settings JSON and migration;
  - session JSON;
  - the mouse/key state machine (`le_key_down`, 166 lines);
  - selection candidates (`layout_candidates`, 159 lines);
  - view-option mapping.

  `le_handle.hpp` (1,868 lines) holds every piece of view and interaction
  state.
- **tcl, gui**: clear boundaries. The GUI talks only through
  `GuiProvider`, and Tcl runs on one thread with GUI actions queued to
  it.
- **codegen**: `Klass` (2,138 lines, 80 methods) and `Field` (1,591
  lines) are both the schema model and the C++/Tcl emitter, building
  bodies by string concatenation (`delete_op_body` is 232 lines,
  `list_compound_parse_lines` 158), even though a template directory
  exists.

## Q2: Is coupling between modules minimal?

From the `#include`s:

```
database  -> generated database
geometry  -> database
core      -> database, geometry
editing   -> database
io        -> database, geometry
pipelines -> core, database, geometry
api       -> core, database, editing, extension, geometry, io, pipelines
tcl, gui  -> api (C only), core, extension
```

This is acyclic and matches CLAUDE.md. Exceptions and costs:

- **api ↔ extension**: the SDK header includes `api.hpp`, and its
  implementation lives in `src/api/extension.cpp`.
- **The generated database couples everything**: one 12.6k-line
  `root.hpp` holds every class, extension classes included (`hello_*`),
  so any schema edit recompiles every module and changes the SDK.
- **geometry → database writes** (`shape_ops`).
- Comments routinely couple modules by name, e.g. geometry citing
  `ViewportCullStage` or `le_set_mouse_position` (276 "see X's own
  (doc) comment" cross-references).

## Q3: Single responsibility and DRY

Functions of 200 lines or more (hand-written C++):

| Lines | Function |
|---:|---|
| 811 | `src/gui/le_gui.cpp:1077` `open_and_run_window` |
| 719 | `src/io/lef_writer.cpp:415` `write_technology_layers` |
| 547 | `src/io/lef_reader.cpp:300` `lefrLayerCbkFn` |
| 260 | `src/io/lef_reader.cpp:1987` `shapes_from_parser` |
| 259 | `src/io/def_writer.cpp:704` `write_net_path` |
| 250 | `src/io/lef_writer.cpp:2174` `write_lef` |
| 213 | `src/pipelines/view_style.hpp:76` `build_for_technology` |
| 213 | `src/gui/components/layer_manager.cpp:236` `draw_layer_manager` |
| 205 | `src/io/def_writer.cpp:1067` `write_def` (15 copy-pasted status / log / return blocks) |

31 functions of 1,496 are 120 lines or longer.

Duplication:

- LEF and DEF readers each carry their own `log_warning`/`log_error`,
  thread-local message bridge, `combine_via_mask` (identical) and
  "Technology: create or take the first" logic.
- `snap_to_grid` (`placement_move.hpp:148`) and `snap_to_grid_value`
  (`shape_resize.hpp:147`) are identical.
- Three `transform(ShapeData, …)` variants with different coverage of
  vias and iterates: the offset version (`geometry.hpp:312`) moves no
  vias, the `InstanceTransform` one moves vias but not iterates or texts,
  and `transform_piece_in_place` handles vias. Callers currently avoid
  the gaps (Move ghosts are converted to drawable rects first), but
  nothing in the names says so.
- `object_filters.hpp:83` and siblings hand-copy the generated
  `RoutingStatus` / `PlacementStatus` / `RouteShape` value lists.
- `expand_iterates` has three near-identical loops.
- `hierarchy::descend_exact` duplicates `descend_one_segment`'s exact
  branch.
- Tcl: 71 hand-rolled `-flag` / `-help` parsing loops across 132 procs,
  plus one per generated proc, instead of one shared option parser.
- GUI: `tcl_quote` exists, but layer names are brace-wrapped by hand
  (`gui_provider.cpp:507,512`, `layer_manager.cpp:288`) and purpose
  names aren't quoted at all.
- Benchmark instrumentation in production: `MemoizingStage::execute`
  reads `/proc/self/status` twice per recompute.

## Q4: Are leaks, deadlocks and segfaults ruled out?

**No.** The good news first:

- **Manual memory**: none. The only `new`/`delete` is the C handle
  (`api.cpp:2847/2855`); RAII is used throughout.
- **Locking**: a script check found no exported `le_*` that takes the
  handle lock and then calls another lock-taking `le_*` (184 of 219
  bodies take it).
- **Mutation listeners** run after unlock, with a re-entrancy guard.
- **Native-format decoding** bounds-checks every count, reference and
  integer.

Confirmed or likely failures are top findings 1–2, 5, 8 and 12 above.
Other memory and safety issues:

- **Unbounded growth**:
  - `CommandHistory`'s undo stack and recall log are never trimmed, and
    each step holds full before/after copies plus `std::function`s. A
    1M-object bulk delete keeps 1M snapshots for the session.
  - `Pool::erase` keeps a dead slot's strings and vectors until the slot
    is reused.
  - Deleting a parent leaves its empty child-vector map keys behind.
- **Algorithmic risk**: generated `delete_<x>` erases from the parent's
  whole child vector, so deleting all routes of a 1M-route Layout is
  O(n²).
- **Concurrency**:
  - LEF/DEF reads from two handles race inside the process-global
    vendored parsers; nothing serializes them.
  - Extension `data<T>()` is unsynchronized between the render-thread
    overlays and other threads.
- **Crafted `.led` files**: a self-referential struct in the embedded
  schema recurses without bound in `skip_value`/`decode_value`;
  multi-GB allocations come from file-declared sizes (caught as
  `bad_alloc`).
- **Rasterize** clamps each node image to 8192 px; a larger visible
  region is silently cut off.

## Q5: Is coverage above 99%?

**No module reaches 99%.** Line coverage over the full ctest suite
(gcov, Debug). Function % is distorted by template instantiations (e.g.
`filter.hpp` has 710 instantiations that never run), so lines are the
meaningful figure.

| Module | Lines | Covered | Weakest files |
|---|---:|---:|---|
| editing | 94 | 98.9% | `command_history.hpp` 97.8% |
| extension | 38 | 94.7% | |
| core | 212 | 94.3% | `flightlines.hpp` 91.7% |
| geometry | 1,206 | 92.7% | `placement_geometry.hpp` 85.7%, `shape_ops.hpp` 92.3% |
| database (hand-written) | 922 | 89.5% | `rename_propagation.hpp` 83.0%, `library_helpers.hpp` 84.4%, `filter.hpp` 85.2% |
| pipelines | 2,464 | 88.4% | `hierarchy_resolver_stage.hpp` 81.8% (186 lines missed), `via_shapes.hpp` 87.2% |
| api | 5,702 | 88.1% | `shape_resize.hpp` 78.5%, `edit_ops.cpp` 84.6%, `api.cpp` 87.2% (517 lines missed) |
| io | 5,796 | 85.9% | `lef_writer.cpp` 72.4% (364 missed), `def_writer.cpp` 79.5%, `codec.hpp` 84.9% |
| tcl (C++) | 1,035 | 80.6% | `le_shell.cpp` 69.7% |
| gui | 2,480 | 43.5% | `secondary_toolbar.cpp` 0%, `property_viewer.cpp` 5.8%, `library_browser.cpp` 8.3%, `le_gui.cpp` 58.1% |
| generated database | 8,527 | 51.0% | `root.hpp` 56.6%; 53 struct headers at 0% (filter metadata) |
| generated api / tcl | 18,048 | ~20% | `edit_ops_defs.inc` 17.3%, `property_accessors_public.inc` 18.4% |
| codegen (Python) | 3,467 stmts | 80% | `schema.py` 71%, `cli.py` 61% |
| tools/le (Python) | 1,671 stmts | 88% | `python_env.py` 74% |

Notes:

- Header-only code is credited only where instantiated, so header
  figures are upper bounds.
- The project's own `coverage` target instruments only `io`, `api` and
  `backend_tests`, and excludes generated code. It can't measure
  pipelines, gui, tcl or codegen.
- The 12.6k-line generated `Root` and about 20k lines of generated
  API/Tcl code are largely unexercised. Several of this review's bugs
  live there (finding 4) or in paths the tests stop short of: the tests
  check return codes, not database state after failure (findings 6, 7
  and 9).
- `le_tcl_procs.tcl` (3,369 lines) has tests but no coverage measurement.

## Q6: Do comments match the code?

Mostly, but the comment volume (16.7k comment lines against 49.9k code
lines) produces drift. Wrong or stale:

- `le_handle.hpp:191`, `le_gui.cpp:1580` and `api.cpp:6631`:
  concurrency claims contradicted by finding 1.
- `api.hpp:62,85,103`: string lifetime (finding 2).
- `lef_reader.hpp:27`: "api.cpp's le_read_lef … accumulates these into
  a persistent, ever-growing handle-owned queue". No such queue exists,
  and production never reads `messages()`.
- `compose_stage.hpp:179`: says `dump_png_cmd` tags the buffer
  `kRGBA_8888_SkColorType`; it uses a Blend2D `BLImage` now.
- `rasterize_blend2d_stage.hpp:986`: "0 (the default)", but the default
  is 8 (`:1197`).
- `piece_kind.hpp:5`: says "three geometry vectors", but the enum has
  five kinds. `:12` cites `HoverTarget`, which exists nowhere.
- `geometry.hpp:452`: `compose()`'s doc sits above `identity_transform`,
  so that function has two `@brief`s and `compose` (`:479`) has none.
  The same happens at `:888`: `find_hit_pieces`' doc sits above
  `point_in_orthogonal_path`.
- `api.cpp:2114`: `arm_move_unlocked`'s doc ("LE_KEY_MOVE/le_arm_move's
  own body … Snapshots each selected piece's current geometry") sits
  above `locked_placement_count_unlocked` (`:2129`).
- `geometry.hpp:779`: cites a "raw-centroid fallback" in
  `get_label_location`; there is none.
- Generated `update_<type>` doc (`root_hpp_j2.py:216`): "no generated or
  hand-written per-field setter exists for this class … see this
  round's own plan/commit message". 90 setters are generated.
- `command_history.hpp:78` cites `GenerateShapesStage` (doesn't exist).
  `command.hpp:75` cites "the 4 hand-written le_delete_* call sites".
  `transaction.hpp` says "~35 id types"; there are 55.
- `filter.hpp:465-476` justifies `strtod` by macOS libc++. `le_shell.cpp:22`
  and `le_gui.cpp`'s shutdown comment also cite macOS (27 macOS/Apple
  references in total in a Linux-only project).

Against CLAUDE.md's comment rules:

- 41 citations of `plans/*.md` in 32 files.
- 39 history or discovery phrases in 24 files, e.g. "found the hard
  way", "confirmed empirically", "decision 6", "this round".
- Known functional gaps recorded only in comments rather than issues:
  - LEF MACRO ORIGIN not applied (`geometry.hpp:387`, also
    `placement_geometry.hpp`);
  - parameterized modules collapse to one Schematic (`sv_reader.cpp`);
  - rotated placements render rotated labels (`compose_stage.hpp`).
- Commented-out code: `lef_reader.cpp` (`lefrSetRegisterUnusedCallbacks`,
  `lefrPrintUnusedCallbacks`). TODOs at `lef_reader.cpp` near the MACRO
  and PIN callbacks.

---

## Suggested order of work

1. **Render serialization** (finding 1) and the **C API string contract**
   (finding 2): crashes waiting to happen in normal GUI + console use.
2. **Undo id repointing** (finding 3) and **atomic `update_`** (finding 4):
   silent data corruption.
3. **Reader integrity** (findings 6, 7, 9): check every `create_*` result,
   read into a scratch `Root` and swap on success, as `load_native`
   already does.
4. **An exception barrier** in every `extern "C"` entry point
   (finding 8), and **cycle guards** in link/rename (finding 5).
5. **Coverage**: assert database state after failed reads and edits,
   cover the generated edit ops and `lef_writer`/`def_writer`, and make
   the `coverage` target span all test binaries.
6. **Structure**: split `api.cpp`, `Geometry` and codegen's
   `Klass`/`Field`. Drop the unused setters and `FanInCollectStage`.
   Pass the 31 long functions through SRP.
