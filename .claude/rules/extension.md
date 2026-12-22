---
paths:
  - "src/extension/**"
  - "src/api/extension.cpp"
  - "examples/**"
  - "cmake/le_*"
  - "cmake/LayoutEngineConfig.cmake.in"
  - "codegen/codegen/extension_*.py"
  - "docs/EXTENSION_SDK.md"
---

# Extension SDK

`docs/EXTENSION_SDK.md` is the authors' reference and the API changelog:
update it, and `examples/templates/AGENTS.md.in` (the short guide every
extension carries), with any change to the SDK. The API is versioned by
`LE_EXTENSION_API_VERSION`. The views are `api/views.hpp`'s, aliased into
`le::ext`; `src/api/extension.cpp` and `views.cpp` implement the header.

How it's built (what each feature does is in the reference):
- `cmake/le_extensions.cmake` builds each directory in `LE_EXTENSION_DIRS`: its
  `le_extension.toml` is checked and ordered by
  `codegen/codegen/extension_manifest.py`, its `le_extension.cmake` calls
  `le_add_extension()`, and they go into the `le_extensions` library with a
  generated `register_all()`, called by `le_shell` and the `le_tcl` module.
  Each `[dependencies]` extension's `<dep>_core` is linked in.
- **Tcl:** `TCL_SWIG`/`TCL_SOURCES` build into `le_tcl` through a generated
  `le_api_extensions.i`; `tcl_procs` are listed in `extensions.json` (build
  tree, and the bundle's `ext/<name>/` copy), which `le_shell`
  (`src/tcl/extension_index.hpp`) checks and sources after the core procs.
- **GUI:** `GUI_SOURCES` build into `le_shell` only, through a generated
  `register_all_gui()`. An extension mode is `InteractionMode::EXTENSION` plus
  `LeHandle`'s mode name; `panels.cpp`'s `ExtensionModeInput` gets its mouse
  events from `le_gui.cpp`, which then leaves the left button alone.
- **Schema:** `schema_ext.py` is merged in by codegen (`--extension <dir>`,
  `extension_schema.py`). Its classes stay out of the core descriptor (its own
  descriptor and `schema_history/`), and `.led` files list the extensions they
  hold objects of (SCHM `"extensions"`), refusing a missing or newer one on
  load. Its migrations (`Migration(extension=, depends_on_core=)`,
  `--target makemigration --migrate-extension <name>`) may only change its own
  classes, and merge into one generated table, each right after the core
  migration it depends on.
- **Prebuilt SDK** (`cmake/le_sdk.cmake`: the `le_sdk` target, `sdk` install
  component, a tree without extensions): two merged static archives (engine
  plus le_tcl_shim.cpp; GUI plus le_shell.cpp), headers and
  `LayoutEngineConfig.cmake`, which reuses `le_extension_manifests.cmake`/
  `le_extensions.cmake` (hence their `LE_VERSION`/`LE_CODEGEN_DIR`/
  `LE_GUI_TARGET` inputs), runs SWIG over `le_api.i` again and relinks
  `le_shell`/`le_tcl.so`. It builds schema-less extensions only, and refuses a
  different compiler major version or string ABI.

Examples, all built and tested by CI:
- `examples/extensions/hello_ext`: the SDK's regression bed (every feature, its
  schema history, migrations and golden files).
- `examples/extensions/parallel_ext` (`le::tbb`, `GUI_SOURCES`, `GUI_ICONS`)
  and `parallel_client_ext` (a dependency's C++ API), in a source build and the
  prebuilt SDK's smoke test.
- `examples/templates/`: `le new-extension`'s `empty`, `full` (every feature
  explained), `command` (C++ Tcl commands, no schema) and `tcl`, each a real
  extension with placeholder names. `AGENTS.md.in`/`CLAUDE.md.in` are `.in` so
  they aren't this repo's agent instructions.
