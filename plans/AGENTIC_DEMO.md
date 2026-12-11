# Agentic placement demo: work log and decisions

The goal is a screen recording that shows an AI agent extending Layout Engine:
1. `pip install` the `le` tool.
2. `le init` a project.
3. Claude Code writes `proto_place` (recursive min-cut placement) and
   `proto_legalize` (snap to sites) as a C++ extension.
4. Run them on a design with more than 1M placements, shown in the GUI.

It should work in Docker on WSL2 and on Linux. The recording script is in
`examples/demo/agentic_placement/README.md`.

## Pieces (one issue, branch and PR each)

| Issue | What | State |
|---|---|---|
| #393 | `le` as a pip wheel (`tools/le/build_wheel.py`, release asset) | PR #394 |
| #395 | Prebuilt SDK: schema-less compiled extensions build without compiling Layout Engine; `command` template | PR #398 (stacked on #394) |
| #396 | `link` duplicates DEF placements with escaped names (found while rehearsing) | PR #399 |
| #397 | `read_verilog` logs every repeated diagnostic (millions of lines at 1M cells) | PR #400 |
| #401 | `read_verilog -netlist` peaks at 11 GB at 1M cells (found while rehearsing) | open, not fixed |
| #402 | Demo kit: `examples/demo/agentic_placement/` (Dockerfile, run.sh, README, make_large_design.py, check_placement.py) | PR (stacked on #398) |
| - | Release v0.3.0 (wheel and SDK assets): **your signed tag** | |

## Decisions

**pip wheel**
- The wheel is written directly as a zip by a stdlib script, with no
  setuptools or pyproject. `le` needs data from outside `tools/le` (the
  release key, `examples/templates/`, codegen's `extension_manifest.py`), so
  a `pip install git+...#subdirectory=tools/le` couldn't see it. The script
  stages that data into `le/_data` and `le/_codegen`, as the PyInstaller
  freeze does.
- It's distributed as a GitHub release asset, signed like the bundle. PyPI
  is left for later (pick a name, set up an account and trusted publishing).

**Prebuilt SDK**
- It covers extensions without `schema_ext.py` only. An extension schema
  changes the core's generated code (Root layout, `ObjectId`, the Tcl shim),
  so those keep the source build. `le` picks the route from the manifests.
- It is a static relink, not a binary plugin. The engine ships as two merged
  static archives:
  - `liblayout_engine.a`: le_tcl's closure plus `le_tcl_shim.cpp`;
  - `liblayout_engine_gui.a`: GUI, ImGui, GLFW and `le_shell.cpp`.
  
  A project compiles its extensions, reruns SWIG over `le_api.i` with their
  `.i` files, and relinks `le_shell` and `le_tcl.so`. Nothing in the
  engine's runtime model changes.
- The archive contents come from walking the targets' link closure at
  configure time, so a new dependency is picked up automatically. Host
  libraries (Tcl, readline, GL, pthread, dl) are found on the user's machine.
  TBB comes from the SDK's bundle (`$ORIGIN`).
- The SDK reuses `cmake/le_extension_manifests.cmake` and
  `cmake/le_extensions.cmake` unchanged except for three input variables, so
  manifest checking and extension targets behave the same as in a source
  build.
- It holds the whole release bundle in `bundle/` (runtime files: procs,
  fonts, libtbb, templates). That duplicates the bundle tarball, but it is
  simple and self-contained.
- ABI: `LayoutEngineConfig.cmake` refuses a different compiler family or
  major version, or a different `_GLIBCXX_USE_CXX11_ABI`. `<format>` and
  friends aren't ABI-stable across GCC 13 and 14. If the default `c++` is
  another version, `le` passes `g++-13` when it's on PATH.
- `[build] toolchain = true` projects keep the source build, because le's
  toolchain is GCC 14 and the release SDK is GCC 13. Alternative, not done:
  pin a gcc 13 pixi environment for SDK builds.
- A release without an SDK (older ones) falls back to a source build.
- A relinked `le_shell` is a plain binary, not the bundle's launcher with
  `runtime/`. It runs on the machine that built it, which is what a project
  needs. `le bundle` copies it the same way.
- `le doctor` isn't SDK-aware yet: it still reports source-build needs for
  an SDK project. The SDK config's own errors name what's missing (Tcl,
  readline, SWIG, compiler).
- The new template `command` (`tally_ext`) is the smallest compiled
  extension with C++ Tcl commands and no schema, and the SDK's smoke test.
  The demo starts from it, so the agent builds on the SDK. `full` has a
  schema and would trigger a source build.
- `.le/sdk` is a symlink to the cached SDK. AGENTS.md tells the agent that
  the headers and `docs/EXTENSION_SDK.md` are there, since an SDK project
  has no Layout Engine source checkout.

**Demo container**
- Ubuntu 24.04 with system GCC 13, matching the Rocky 8-built SDK's major
  version. Checked: the release workflow's SDK (run 48684589008, signatures
  good) builds the reference `proto` extension on this Ubuntu 24.04 with
  `g++-13` in 67 s, and its 4 tests pass.
- Claude Code is installed with its native installer. Its config is kept in
  a named volume (`CLAUDE_CONFIG_DIR`), so you log in once.
- `le` is not preinstalled; the recording shows `pip install`. It goes into
  a venv that's first on PATH (Ubuntu's Python is externally managed).
- Display: WSLg sockets on WSL2, the X11 socket plus `xhost` on Linux.
  There's no GPU passthrough beyond `/dev/dri` when present, because Layout
  Engine renders on the CPU (Blend2D) and only presents through GL.

## Rehearsal results

The rehearsal ran natively on this WSL2 Ubuntu 24.04 (GCC 13.3, 32 threads),
before Docker was available here; the container was checked after the
release (below).
- **SDK.** Built locally from a Release tree with no extensions, using the SDK
  branch plus both fixes.
- **Release.** Published as a signed fake v0.3.0 through le's test overrides
  (`LE_GITHUB_URL`, `LE_RELEASES_URL`, `LE_RELEASE_ALLOWED_SIGNERS`), which
  exercises the real download, signature check and SDK build.
- **`le` from the wheel.** `pip install` into a venv, then
  `le init chip`, `le new-extension proto --template command`,
  `le add proto --path proto` and `le install`. `le install` took 77 s: it
  verified the signed SDK (44 MB) and built and relinked against it.
  `le test proto` passes.
- **Reference extension** (what Claude is asked to write):
  - `proto_place`: recursive min-cut, BFS initial partition, FM with
    terminal propagation, leaf spreading, parallel across regions.
  - `proto_legalize`: Tetris onto row segments.
  
  It builds through `le test` in 76 s (the `.i` change recompiles the Tcl
  wrapper), and its tests pass: placement, legality, orientation, no
  overlaps, undo, help.
- **1M cells** (61 × AES_1, 1,007,049 cells):

  | Step | Time |
  |---|---|
  | `read_verilog` | 25 s |
  | `read_def` | 1.4 s |
  | `link` | 2.7 s |
  | `proto_place` | 3.5 s |
  | `proto_legalize` | 1.9 s, 0 failures, mean displacement 0.7 µm |
  | `undo` / `redo` | 0.2 s each |

  `check_placement.py` finds 0 problems in the written DEF: on rows, on the
  site grid, row orientation, no overlaps. Density per 50 µm bin is 0.70 to
  0.74 inside the die.
- **Memory:** 2.2 GB held, 11.3 GB peak during `read_verilog` (#401).
  Placement and its undo steps add little.
- **GUI under WSLg:** `show_gui` opens with the 1M placed design and F fits
  it. At full zoom, sub-pixel cells are culled, so the die looks patchy.
  That's rendering, not placement holes.

What the rehearsal changed:
- **`link` doubled escaped-name cells.** Fixed in #396.
- **`read_verilog` flooded the console.** Fixed in #397.
- **The `command` template's Tcl test** was missing `-placement_status`.
  Fixed in #398.
- **Tcl `get_properties` on one object returns a one-element list.**
  Agents should `lindex ... 0` it. AGENTS.md could say so; not done.
- **README commands.** `open_design <lib>/<top> -view layout`, not
  `current_layout`, makes the layout the GUI's and `dump_png`'s view.
  `show_gui` refuses to run from a batch script.
- **The Rocky 8 SDK didn't link.** The release workflow's SDK smoke test
  failed: Blend2D's JIT needs `shm_open`, which glibc 2.28 keeps in librt.
  The SDK config now links `rt`; fixed on #398.
- **Placer pitfalls a live agent may hit too:**
  - an FM balance slack that lets a small region put every cell on one side
    loops forever (guard: never empty a side);
  - Tetris that only moves cells right fails near row ends.

Follow-ups, not done:
- Changing an extension's `.i` recompiles Layout Engine's whole SWIG wrapper,
  about 60 s per Tcl-signature change. A separate SWIG module per extension
  would make that a few seconds.
- `le install` prints CMake's full configure and install output; a quieter
  mode would look better on camera.
- `le doctor` doesn't know the SDK route.

## Release and container

- **v0.3.0** was released from `ee5eef3` (signed tag). The release workflow
  published the bundle, the SDK and the wheel, each with a good signature.
- **The README's steps against the published assets** worked in a fresh
  venv: `pip install` of the wheel, `le init`, `le new-extension proto
  --template command`, `le add`. `le install` took the SDK route in 80 s,
  and `le test proto` passed. With the reference `proto` copied in (the "If
  a take goes wrong" steps) it built in 75 s and its 4 tests passed.
- **The container:** `run.sh` under Docker ran the whole flow correctly.
