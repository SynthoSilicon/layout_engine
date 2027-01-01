# Layout Engine

C++23 EDA layout tool: reads LEF/DEF and SystemVerilog into an in-memory
database, renders it through a layer-based, Blend2D-backed pipeline, and
edits it from a Tcl shell (`le_shell`) with a Dear ImGui window. The goal is
an architecture for editing hierarchical designs with millions of objects.
User-facing docs live in `docs/` and never link into `plans/`, which holds
design docs, research and benchmark history.

Each module's details are in `.claude/rules/<module>.md`, which Claude Code
loads when it opens a file of that module. Other agents, and anyone planning
a change before opening its files, should read the rule first. Put new
module details there, not here.

## Requirements (non-negotiable)

- Target: Linux servers, little/no GPU. Optimize for memory and CPU, not GPU.
- Tests are written alongside the code they cover, not after.
- Performance decisions must be backed by a benchmark, not intuition.
- C++23. Keep abstractions minimal and justified by present, not hypothetical, needs.
- Keep responses and docs concise.

## Layout

| Path | What | Rule |
|---|---|---|
| `src/database/`, `codegen/` | the object-pool database, generated from `schema.py`; connectivity across hierarchy | `database.md` |
| `src/geometry/`, `src/core/` | geometry over the database's shapes; header-only code several modules share | `geometry.md` |
| `src/pipelines/` | the render pipeline | `pipelines.md` |
| `src/liberty/` | Liberty libraries: what `read_liberty` makes, and the compiled model timing reads | `liberty.md` |
| `src/schematic/` | what a schematic view shows, and its placement and wiring | `schematic.md` |
| `src/io/` | LEF/DEF, SystemVerilog, SPEF, the native `.led` format | `io.md` |
| `src/editing/`, `src/api/` | undo/redo; the C++ API (`views.hpp`) and `le::edit` ops every front end calls | `api.md` |
| `src/tcl/` | the Tcl commands and `le_shell` | `tcl.md` |
| `src/gui/` | the Dear ImGui GUI | `gui.md` |
| `src/extension/`, `examples/` | the extension SDK, its examples and templates | `extension.md` |
| `tools/le/`, `toolchain/` | `le`, the package manager, and its toolchain | `le.md` |
| `.github/`, `Dockerfile.*`, `cmake/` | CI, releases, bundles | `release.md` |
| `src/lefdef/` | vendored Si2 LEF/DEF parser: never hand-edit | `io.md` |

## Rules that cross modules

- **Edits** go through `le::edit` (`src/api/edit_ops.hpp`), which validates,
  records undo and logs the change; the caller holds the exclusive lock.
  `Root::update_x` is the only way a pooled field changes after creation. An
  edit through a mutable `get_x()` pointer is invisible to the change log:
  call `note_<klass>_changed(id)`.
- **Locks:** a `ReadView`/`WriteView` holds the session's lock. Taking it
  again on the same thread deadlocks (debug builds abort).
- **State** lives on `LeHandle`, never in globals: `le_shell` and `le_tcl`
  each link their own copy.
- **Generated code** is written into `<build>/generated/`, never the source
  tree; change `src/database/schema.py` or `codegen/` and rebuild. A schema
  change needs a version bump, snapshot, migration and golden files,
  committed together (`regen-database` skill). Never re-baseline: users have
  saved `.led` files, so an earlier version's snapshot, migration and golden
  files are never deleted or regenerated.
- **Saved (cached) values:** with any new cache, call
  `le::saved_values::check` (`src/core/saved_value_check.hpp`) where the value
  is returned; with `LE_CHECK_SAVED_VALUES` set, as ctest sets it, a Debug
  build then aborts on a stale one. The render stages', flightlines' and GUI
  lists' caches don't have it yet. Key a value saved outside its `LeHandle` by
  `Root::serial()` and `mutation_version()`, never by the Root's address.
- **The extension SDK:** update `docs/EXTENSION_SDK.md` and
  `examples/templates/AGENTS.md.in` with any change to it.

## Build and test

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j4
ctest --test-dir build --output-on-failure
```

- Keep `-j4`: more runs out of memory.
- `build_release` (Release) is for benchmarks and performance testing, built
  on demand: don't rebuild it after every change.
- The `build-test` skill has the steps and benchmarks; `docs/BUILD.md` the
  toolchain, sanitizer, coverage and Profile (Tracy) trees. Compilers: GCC
  13+ or Clang 19+, both in CI.
- `ENABLE_COVERAGE` is cached and forces `-O0`: pass `-DENABLE_COVERAGE=OFF`,
  or use a fresh tree, for real numbers.
- If `src/lefdef/` fails to build, suspect stale in-source objects from
  another toolchain: delete them as `docs/BUILD.md` shows.
- Layout Engine must stay embeddable with `add_subdirectory` (`le` projects
  build it that way): use `PROJECT_SOURCE_DIR`/`PROJECT_BINARY_DIR`, never
  `CMAKE_SOURCE_DIR`/`CMAKE_BINARY_DIR`.
- Each module's tests are beside it in `tests/` (GTest). They run in
  parallel, one process each, and other build trees may run them at the same
  time: scratch files go through `le::test::scratch_path`
  (`src/test_support/scratch_dir.hpp`), Tcl tests use `[pid]` or
  `file tempfile`. `scripts/check_test_scratch_paths.py` (a ctest) fails on a
  temp path that isn't unique to its process.
- `random_edits_tests` runs seeded random edits, undo and reloads with the
  saved-value checks on.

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
