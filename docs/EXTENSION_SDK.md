# Layout Engine Extension SDK

How to write an extension: your own C++, Tcl commands and data files, kept
in your own repository and built into Layout Engine without editing it.

**Extension API version: 1** (Layout Engine 0.3.x, the first with extension support). See the [changelog](#changelog).

Extensions are added to Layout Engine through a **project**: a directory
whose `le_project.toml` names a Layout Engine and the extensions to build
into it. The `le` tool builds, tests, runs and bundles it (below).

## Two kinds of extension

| | Script | Compiled |
|---|---|---|
| Contains | Tcl procs, data files | C++ (and usually Tcl too) |
| Needs a compiler | no | yes |
| Manifest `[contents]` | `tcl_procs`, `resources`, `tcl_tests` | adds `cmake` (and `schema` for database classes) |
| Template | `le new-extension --template tcl` | `le new-extension` (`--template empty`), `--template command`, or `--template full` |

A compiled extension is compiled into `le_shell` and the `le_tcl` module.
There's no binary plugin interface. Without database classes (no `schema`)
it builds against a release's **prebuilt SDK**: only the extensions are
compiled, then `le_shell` and `le_tcl` are relinked, in a minute or so. With
them, Layout Engine is built from source with it, since its classes change
Layout Engine's own generated code.

### The prebuilt SDK

`le install` uses it when Layout Engine comes from a GitHub release (a tag
or a version range, signed), no compiled extension has a `schema`, and
`[build] toolchain` is off. It downloads
`layout_engine-sdk-linux-x86_64-vX.Y.Z.tar.gz` and its signature, checks it
against Layout Engine's release key like the bundle, and builds the
extensions in `.le/build` with `find_package(LayoutEngine)` (its
`lib/cmake/LayoutEngine/LayoutEngineConfig.cmake`). A release without an
SDK falls back to a source build.

It needs cmake 3.25+, SWIG 4, Tcl's, OpenGL's and zlib's development files,
and the compiler the SDK was built with: GCC 13 for the Linux release (the SDK
holds C++ code that passes standard-library types, so another major version
isn't safe). If the default `c++` is another version, `le` uses `g++-13`
when it's on PATH; otherwise set `CXX` or `cmake_args`. The SDK is built on
Rocky Linux 8 (glibc 2.28), so it links on newer distributions with GCC 13,
such as Ubuntu 24.04's default compiler.

To make one from a build tree with no extensions:

```
cmake --build <tree> --target le_sdk
cmake --install <tree> --component bundle --prefix <sdk>/bundle
cmake --install <tree> --component sdk --prefix <sdk>
```

## Adding extensions: a project

`le` is `tools/le/bin/le` in a Layout Engine checkout (Python 3.11+), or
`le` in a release bundle.

```
my_chip/                  your repository
  le_project.toml         what you want: a Layout Engine and your extensions (commit it)
  le_project.lock         what was installed: exact commits and signing keys (written by le; commit it)
  layout_engine/          optional: a git submodule, if you build from a checkout
  ext/acme_router/        your own extensions (le_extension.toml, ...)
  .le/                    le's work area: sources, build, bundle (don't commit it)
```

```
cd my_chip
git submodule add https://github.com/SynthoSilicon/layout_engine.git layout_engine
layout_engine/tools/le/bin/le init --layout-engine-path layout_engine   # or omit it for a signed release
le add acme_router --path ext/acme_router                     # an extension in this repository
le add acme_drc --github acme/acme_drc --version ">=1.4, <2" --publisher acme   # one from GitHub (le trust acme ... first)
le test acme_router                                           # its tests
le shell                                                      # rebuilds if anything changed, then runs le_shell
le bundle /opt/my_chip                                        # a self-contained, relocatable copy to deploy
```

- `le` builds Layout Engine from source with the project's extensions
  (with `add_subdirectory`, in `.le/build`; `compile_commands.json` is
  there for editors). A project whose extensions are all Tcl-only, with
  Layout Engine from a GitHub release, uses the signed release bundle and
  needs no compiler; one whose compiled extensions have no database
  classes builds them against the release's prebuilt SDK (above).
- Every install prints `-- Extension acme_router 1.4.0 (compiled, ...)`
  for each extension, or every problem it found with the manifests (an
  incompatible `[compatibility]` range, a missing dependency, a shared
  prefix).
- `[build]` in `le_project.toml` sets the build type, `jobs`, and
  `cmake_args` for any other CMake option, e.g.
  `cmake_args = ["-DLE_ENABLE_TRACY=OFF"]`.
- A source build needs Python 3.11-3.13 on `PATH`, but not codegen's
  packages: `le` installs them into its own Python environment.
- `le doctor` lists anything the project's build needs that this machine
  lacks, with the package to install; `le install` runs it before the
  first source build.
- `le toolchain` builds the project with le's own toolchain instead (GCC,
  CMake, every library and Python, from conda-forge, without root), so a
  machine needs no compilers or development packages at all.
- **Upgrading:** move the submodule to the new tag (or change the
  `[layout_engine]` version range and `le update layout_engine`), then
  `le install`. An extension needs changes only if its `[compatibility]`
  range doesn't cover the new version, the extension API version changed
  (see the [changelog](#changelog)), or a core migration renamed a class
  its schema refers to (the build names the `schema_ext.py` line to
  update).
- `le check design.led` says whether a saved file opens in this project.

Reference for every command and file: `tools/le/README.md`.

## Writing one: quick start

1. Create it: `le new-extension my_ext --directory ext/my_ext` copies a
   template, renamed: the name, the prefix (`--prefix`, default
   `MyExt`) and every class, purpose, function and Tcl command derived
   from them. `--template` picks it:
   - `empty` (the default): a compiled extension that registers itself and
     has one test, for when you know what you want.
   - `full`: one of everything an extension can have, with comments
     explaining each: a database class drawn in the Layout view, edits as
     undo steps, Tcl commands, a GUI window, menu item, toolbar button and
     shortcut, settings, an overlay, a mutation listener, a resource, and
     C++ and Tcl tests. Start here to learn, and delete what you don't need.
   - `tcl`: Tcl procs only, needing no compiler.

   It starts at schema `0.1.0` with no history. The directory name doesn't
   matter; the manifest's `name` does. Whatever the template, it also gets
   `AGENTS.md`: instructions for AI coding agents with a short
   guide to this SDK that points into this reference, and `CLAUDE.md` pointing Claude Code at
   it. `le install` keeps its SDK section current with the project's Layout
   Engine; put your own notes after it. `le agents` adds both files to an
   older extension.

   It has no license unless you name one: `--license apache-2.0`, `mit`,
   `bsd-3-clause` or `proprietary` writes `LICENSE`, with `--copyright
   "NAME"` as its holder. Without a license nobody else may use a published
   extension. The template code itself puts no condition on your choice.
2. Add it to the project, run its tests and try it: `le add my_ext --path
   ext/my_ext`, `le test my_ext`, `le shell`. Edit, then `le test` or
   `le shell` again: they rebuild what changed.

## Directory layout

```
my_ext/
  le_extension.toml          manifest (required)
  le_extension.cmake         build details (compiled extensions only)
  AGENTS.md, CLAUDE.md       instructions for AI coding agents
  include/my_ext/...         public headers
  src/...                    core C++: no Tcl or GUI dependency
  tcl/my_ext.i               SWIG declarations of the Tcl commands
  tcl/my_ext_tcl.cpp         the commands' C++
  tcl/my_ext.tcl             procs: flags, help, calls into the commands
  gui/my_ext_gui.cpp         windows and menu items (Dear ImGui)
  tests/...                  GoogleTest sources and Tcl test scripts
  data/...                   resources
```

Nothing outside this directory is referenced. Every manifest path must stay
inside it.

## The manifest: `le_extension.toml`

```toml
[extension]
name        = "my_ext"           # required
version     = "1.2.0"            # required
prefix      = "MyExt"            # required
description = "What it does"     # optional

[compatibility]
layout_engine = ">=0.3, <0.4"    # optional, recommended
extension_api = 1                # required

[dependencies]                   # optional
other_ext = ">=2.0"

[contents]                       # all optional
cmake      = "le_extension.cmake"
schema     = "schema_ext.py"
migrations = "migrations/"       # default: migrations/ beside the schema
tcl_procs  = ["tcl/my_ext.tcl"]
tcl_tests  = ["tests/my_ext_test.tcl"]
resources  = ["data/"]
```

| Key | Meaning |
|---|---|
| `name` | snake_case (`[a-z][a-z0-9_]*`), unique among the extensions in a build. It names your C++ symbols (`le_ext_<name>_register`), targets (`<name>_core`) and install directory (`ext/<name>/`). |
| `version` | `MAJOR.MINOR.PATCH`: your package's version. |
| `prefix` | PascalCase, unique among the extensions in a build. Start your class names with it; start your Tcl commands with its snake_case form (`MyExt` → `my_ext_...`). |
| `layout_engine` | Comma-separated constraints (`>=`, `>`, `<=`, `<`, `==`, `!=`; a bare version means `==`; omitted parts are 0, so `>=0.2` means `>=0.2.0`). The build refuses a Layout Engine version outside it. |
| `extension_api` | The SDK version you wrote against. The build refuses any other. |
| `[dependencies]` | Other extensions, each with a constraint. They must be in the same build, and they load before you. A compiled one's core library is linked into yours (below). |
| `cmake` | Your build file; its presence makes the extension compiled. |
| `schema` | Your database classes (see [Database classes](#database-classes)); also makes the extension compiled. |
| `migrations` | Your schema migrations; defaults to `migrations/` beside the schema. |
| `tcl_procs` | Tcl files sourced at startup, after Layout Engine's own procs and your dependencies', in the order listed. |
| `tcl_tests` | Tcl test scripts, run by `le test` (see [Testing](#testing)). |
| `resources` | Files or directories installed into the bundle under `ext/<name>/`, at the same relative paths. |

Extensions load in dependency order; extensions that don't depend on each
other load in name order. `le install` reports every manifest problem at once:
bad names, a clashing name or prefix, an incompatible version, a missing
dependency or a cycle.

## `le_extension.cmake`

A compiled extension's build file calls `le_add_extension()` once, with
paths relative to the extension directory:

```cmake
le_add_extension(my_ext
    CORE_SOURCES  src/my_ext.cpp          # required; must define le_ext_my_ext_register
    CORE_INCLUDE  include                 # your public include directories
    TESTS         tests/my_ext_test.cpp   # GoogleTest, built as my_ext_tests
    TCL_SWIG      tcl/my_ext.i            # SWIG declarations of your Tcl commands
    TCL_SOURCES   tcl/my_ext_tcl.cpp      # their C++ (needs Tcl; le_tcl only)
    TCL_INIT                              # TCL_SOURCES define le_ext_my_ext_init_tcl
    GUI_SOURCES   gui/my_ext_gui.cpp      # windows and menus; define le_ext_my_ext_register_gui
    GUI_ICONS     gui/icons.svg           # your own icons, as my_ext/icons.hpp (GUI_SOURCES only)
    LINK          Boost::graph            # your own third-party dependencies
)
```

This builds `my_ext_core` (a static library linked against
`le::extension_sdk`), with Tcl `my_ext_tcl` (linked into the `le_tcl`
module only), and with `GUI_SOURCES` `my_ext_gui` (linked into `le_shell`
only). Your core library must not depend on Tcl or the GUI. Its tests
can run without either.

**Parallelism: `LINK le::tbb`.** oneTBB's headers and library, the ones
Layout Engine itself runs on (a source build's `TBB::tbb`; the prebuilt
SDK's bundled `libtbb.so` and its headers). Parallel loops
(`oneapi::tbb::parallel_for` and the rest) then share Layout Engine's
thread pool, whose size `set_max_concurrency` caps process-wide (TBB's
`global_control`): an extension's loops never use more threads than the
session allows. Prefer it to threads of your own, which nothing caps.

**Calling another extension's C++.** Each `[dependencies]` extension's
core library (`<dep>_core`) is linked into yours, with its `CORE_INCLUDE`
directories: include its public headers (`#include <dep_ext/api.hpp>`)
and call its functions, no `LINK` needed. Its Tcl and GUI libraries are
not. A dependency cycle is refused when the manifests are read, so two
extensions can't use each other's C++. `examples/extensions/parallel_client_ext`
calls `parallel_ext`'s this way.

Every one of these targets, and `my_ext_tests`, compiles with
`-Werror=return-type`: a non-void function that can fall off its end
fails the build rather than crashing an optimised one. The flag is
private to your targets.

## C++: `<le/extension.hpp>`

### Registration

Every compiled extension defines exactly this function, and states the API
version it targets:

```cpp
#include <le/extension.hpp>

static_assert(LE_EXTENSION_API_VERSION == 1, "my_ext targets extension API v1");

void le_ext_my_ext_register(le::ext::Registry &registry)
{
}
```

At startup, `le::ext::register_all()` adds each extension's name and version
to the registry, then calls its register function, in dependency order and
once. In API 1 the registry only lists extensions
(`le::ext::registry().extensions()`); windows and menus register
separately, from `GUI_SOURCES` (below).

### `ExtensionContext`: working with a session

A session is the database and view state that `le_shell`'s console and
GUI share, owned by an `le::Session`. Make a context for it with its handle
(`session.handle()`, or `tcl_session()` in a Tcl command) and your
extension's name:

```cpp
le::ext::ExtensionContext ctx(session.handle(), "my_ext");
```

| Member | Use |
|---|---|
| `read()` | A `ReadView`: `view.root()` is a `const le::Root &`, held under a shared lock for the view's lifetime. |
| `write(label)` | A `WriteView` whose edits are one undo step named `label` (below). Call `view.fail()` if the operation failed: its edits are rolled back when the view ends. Inside a typed Tcl command, which is already a step, it joins that one, and `fail()` rolls back only the view's own edits. |
| `write()` | A `WriteView` that opens no undo step, held under an exclusive lock. `view.root()` is a `const le::Root &`; `view.unrecorded_root()` is the writable `le::Root &`, for bulk work such as importing: edits through it aren't validated or recorded for undo. When the view ends, it wakes the renderer, and bumps the database's mutation version if `unrecorded_root()` was used. |
| `transaction(label)` | A `Transaction`: the edits made while it lives, through any of its views, become one undo step named `label`, rendered once when it ends. Call `fail()` if the operation failed: those edits are rolled back when it ends. Inside a step that is already open it joins that one, and `fail()` rolls back only the edits made since it opened. |
| `data<T>()` | Your state of type `T` for this session, default-constructed on first use and destroyed with the session. Unsynchronized. |
| `with_data<T>(fn)` | Calls `fn(T &)` on that state with it locked against every other `with_data<T>()` on any thread, and returns what `fn` returns. Use it for state another thread also touches (below). Don't nest it for the same `T`. |
| `liberty_libraries()` | The view's `liberty_libraries()`, for code that has the `Root` but not its view. Call it with a view open: it takes no lock. |
| `other(name)` | A context on the same session for the extension called `name`, to reach its `data<T>()`/`with_data<T>()` (usually a dependency's, behind the C++ API it publishes); an error (`std::expected`) if no such extension is built in. `ExtGuiContext::other` does the same in GUI callbacks. |
| `current_layout()`, `current_schematic()`, `current_abstract()`, `current_technology()` | The session's current object (what Tcl's `current_layout` etc. set), as an `le::LayoutId` etc.; invalid if none. `ReadView` and `WriteView` have the same accessors. |

**Editing.** A `WriteView` has `create_<type>`, `update_<type>` and
`delete_<type>` for every database class, your own included. They take and
return database types (`le::LayoutId`, `<Type>Data`, lengths in dbu) and
return `std::expected`, whose error is a message:

```cpp
std::expected<le::MyExtMarkerId, std::string> add_marker(le::ext::ExtensionContext &ctx, const std::string &name)
{
    le::ext::WriteView view = ctx.write("my_ext_add_marker " + name);
    const auto marker = view.create_my_ext_marker({.layout = view.current_layout(), .name = name});
    if (!marker)
        view.fail(); // rolls back the view's edits when it ends
    return marker;
}
```

- `create_<type>(<Type>Data)` checks that the parent, owner and references
  in the data exist, and that the name is unique: among its siblings
  (a Terminal in its Abstract, a Design in its Library) or in the whole
  database (a Library, Layer, Site, Via, ViaRule or NonDefaultRule).
- `update_<type>(id, <Type>Changes)` applies the members you set:
  `view.update_shape(shape, {.layer = metal2})`. `<Type>Changes` has one
  `std::optional` per field `update_<type>` in Tcl can change, including
  the parent, which moves the object. A rename or move is checked the same
  way. An optional reference set to an invalid id (`{.net = le::NetId{}}`,
  or `-net {}` in Tcl) is cleared. Any other single `is_optional` field
  (a number, bool, string, enum or embedded struct) has a
  `bool clear_<field>` member too: `{.clear_load = true}`, or `-load {}`
  in Tcl, unsets it (setting both is refused).
- `delete_<type>(id)` also deletes everything the object owns, as Tcl's
  `delete_<type>` does.

**Undo.** These calls record into the open undo step: the one
`write(label)` opened, or the typed Tcl command's. Edits made straight
through `view.unrecorded_root()` (`unrecorded_root().create_library(...)`) are not recorded and
can't be undone; use them for bulk work, such as importing data, where undo
isn't wanted. An object keeps its id through undo and redo, so ids your
extension holds stay valid.

**Locks.** A view holds the session's lock, so don't open another one on
the same thread while you hold a `ReadView` or `WriteView`; that deadlocks
(a debug build of Layout Engine aborts instead, naming both).
The same goes for `ExtensionContext`'s `current_*()` and for
`write(label)`/`transaction()` while a view is open: inside a view, use the
view's own members. Keep views short,
because a view blocks rendering (`write()`) or edits (`read()`).

### Microns and shapes

The database stores lengths in dbu. `units()` on a `ReadView` or `WriteView`
converts at the Technology's scale (DATABASE MICRONS), rounding microns to
the nearest dbu as Tcl does. It's an error until a Technology has been read:

```cpp
const auto units = view.units();                     // std::expected<le::ext::Units, std::string>
const le::Rect rect = units->to_dbu(le::ext::RectUm{{0, 0}, {2, 1}});
const le::ext::RectUm box = units->to_um(view.shape_bbox({shape}).value());
```

`Units` has `to_dbu` for a length, `PointUm` and `RectUm`, and `to_um` for a
length, `Point`, `Rect` and a `Polygon`'s points.

### Physical quantities and user units

A field of type `time`, `capacitance`, `resistance`, `voltage`, `current`,
`power` or `frequency` is a `double` in SI units (seconds, farads, ohms,
volts, amperes, watts, hertz) in C++. Tcl, `-filter`, `get_properties`,
`report_properties` and the Properties panel use the session's user units
instead: by default ns, pF, kohm, V, mA, mW and MHz. Setting a `time`
field to `1.5` from Tcl stores `1.5e-9`, and `-filter {.delay < 2}` means
2 ns. Changing the units changes only what's shown and parsed:

```cpp
le::UserUnits units = view.user_units(); // SI per user unit: units.time == 1e-9
units.time = 1e-12;                       // ps
view.set_user_units(units);               // a WriteView; false (no change) for a scale <= 0
```

In Tcl: `set_user_units -time ps -capacitance fF`, `get_user_units` and
`report_units`. The units belong to the session and aren't saved. Such a
field must be on a pooled class (not in an embedded struct). It may be a
list (`is_list=True`, also with `shared_array=True`, a
`le::SharedArray<double>`): Tcl takes and returns every element in user
units (`-slews {0.01 0.05 0.2}` in ns). `-filter` can't compare a list, as
for any list. Its `example` (one element, for a list) is in SI.

`WriteView::build_shape(owner)` builds one Shape from geometry in microns
and creates it undoably, like `create_shape`:

```cpp
const auto shape = view.build_shape(le::ShapeOwner::my_ext_marker(marker))
                       .layer(metal1)                  // or .purpose(le::ShapePurpose::DEBUG)
                       .rect(0, 0, 2, 1)
                       .polygon({{0, 0}, {1, 0}, {0.5, 0.75}})
                       .path(0.1, {{0, 5}, {10, 5}})   // width, then points
                       .create();                      // std::expected<le::ShapeId, std::string>
```

`create()` returns the first problem instead: no Technology, a polygon with
fewer than 3 points, a path with fewer than 2 or a width that isn't
positive, or whatever `create_shape` rejects. Use the builder while the
view it came from is open.

### Shape operations

The views run the `shape_*` Tcl commands' operations on Shapes and Wires
(a route's compact wiring, read as the Shape `le::wire_to_shape` makes of
it), in dbu (`le::shape_ops` types, from `<le/extension.hpp>`):

| Member | Result |
|---|---|
| `shape_bbox(shapes)` (`ReadView` and `WriteView`) | The bbox of the shapes together, as an `le::Rect`. |
| `shape_copy(shapes, layer, parent)` | One new Shape per input, on `layer`. |
| `shape_boolean(a, b, op, layer, parent)` | One new Shape: `le::BooleanOp::Or`, `And` or `Not` (a minus b) of the two sets. |
| `shape_to_polygons(shapes, layer, parent)` | One polygon-only Shape per input. |
| `shape_to_rects(shapes, direction, layer, parent)` | One rect-only Shape per input, cut along `le::FractureDirection`. |
| `shape_size(shapes, dx, dy, layer, parent)` | One Shape per input, grown (or, negative, shrunk) by `dx`/`dy`. |
| `shape_outline_paths(shapes, width, layer, parent)` | One path-only Shape per input, along its outline. |
| `shape_change_layer(shapes, layer)` | Moves each input onto `layer` in place (a Wire onto a layer only). |
| `remove_shape_piece(shape, kind, index)` | Removes one rect, polygon or path (`le::PieceKind`) and its mask; later ones shift down. A Wire has paths only. |
| `set_wire_shape(wire, shape)` | Stores an `le::ShapeData` as an existing Wire: its layer, paths, vias and wiring. The Wire keeps its Route. |

`shapes` is a `std::vector<le::GeometryId>`, each a `le::ShapeId` or
`le::WireId`, so `{id}` or `{a, b}` works too. `layer` is a `le::shape_ops::LayerOrPurpose`,
`{.layer = id}` or a layer-less `{.purpose = le::ShapePurpose::DEBUG}`;
where it's optional, leaving it out keeps each input's own. `parent` is
optional: an Abstract or Layout puts the new shapes in its free-standing
shapes (never written to LEF/DEF), and an Obstruction, TerminalPort, Route,
Blockage or PhysicalPortSegment in its own shapes. Left out, it's the open
view's Abstract or Layout. The operations that create shapes return their
ids and, like the rest of `WriteView`'s edits, are undoable.

A router writes its wiring as Wires, which take much less memory than
Shapes. `le::shape_to_wire` packs one layer's paths and vias, or returns
nullopt if a Wire can't hold them: it takes horizontal and vertical paths
and vias the layout or technology defines, in 32-bit coordinates. Keep the
rest as a Shape of the route.

```cpp
le::ShapeData wiring{.layer = m1,
                     .paths = {le::Path{.width = 100, .polygon = {.points = {{0, 0}, {5000, 0}, {5000, 3000}}}}},
                     .vias = {le::ShapeVia{.via_name = "VIA1", .origin = {5000, 3000}}}};
if (auto wire = le::shape_to_wire(view.root(), wiring, route))
    const auto id = view.create_wire(std::move(*wire)); // or create_wire_batch, for many

// Rerouted: change what the wire holds now.
le::ShapeData changed = le::wire_to_shape(view.root(), *view.root().get_wire(wire_id));
changed.paths[0].polygon.points.back().y = 4000;
const auto stored = view.set_wire_shape(wire_id, changed);
```

A path as wide as `le::default_routing_width`, and a via with no width,
follow the net's rule from then on.

### Selection, the design view, rulers and files

The views also reach the session's state beyond the database, in the same
types the database uses (ids, dbu). None of it is undoable or counts as a
database change, except reading a file. Every read is on `ReadView` and
`WriteView`; every change is on `WriteView`.

| Member | Use |
|---|---|
| `selection()` | The selection, in the order it was made: a `std::span<const le::SelectedObject>`, each a `le::ShapePiece` (one rect, polygon, path, via or via array of a Shape or Wire), a whole `le::RowId`, `PlacementId` or `RegionId`, or a whole `le::RenderedObject` (an object of a class with `render=`, yours included; `le::object_id(object)` gives its id, e.g. a `MyExtMarkerId` in the `le::ObjectId`), or a netlist object, a `le::SchematicObject`: an Instance, Net, Pin or Port with its `le::Occurrence` from the current Schematic. Valid while the view lives. |
| `selection_version()` | Bumped on every selection change. |
| `select(object)` | Adds a whole object (`le::SelectableObject`): every piece of a Shape, Wire, Route or PhysicalPort, or a Row, Placement, Region, rendered object (`*le::rendered_object(marker_id)`) or netlist object (`le::SchematicObject{net_id, occurrence}`). An error if it doesn't exist or has no geometry. |
| `select_entry(entry)`, `deselect(entry)`, `clear_selection()` | Adds or removes one `SelectedObject` (a single piece, say), or clears the selection. |
| `schematic_contents()`, `set_schematic_contents(contents)` | What the schematic view shows: a `le::schematic::Contents`. `le::schematic::show_path(root, contents, points)` and `show_clock(root, connectivity, contents, nets, options)` (`<le/schematic.hpp>`) fill one with a path, such as one of your own timing paths, or a clock network, and `show_fan(root, connectivity, contents, from, options)` with what drives an object or is driven by it. `collapse(root, logic, contents, options)` draws the bits of a bus, the registers of one and chains of buffers as one each, with named branches where bits of a bus go elsewhere (`SymbolKind::BUS_TAP` in a `Scene`, whose wires are `tap_wires`); an inverter stays out where a chain would otherwise invert, and `options.split` (the user's setting: `schematic_register_split()`) keeps registers with different clock, set or reset nets apart. Setting them opens the schematic window. Not undoable. |
| `open_schematic(design)` | Shows a Design's netlist there, and makes it the current Schematic. |
| `cell_logic()`, `set_cell_logic(logic)` | What each cell does, by its name, which its symbol there is drawn from: a `le::schematic::CellLogicLibrary`. `le::schematic::read_cell_logic(path, logic)` (`<le/schematic.hpp>`) adds a Liberty file's cells to one, and `load_libraries` (below) those of the libraries it loads. Not undoable, nor saved. |
| `liberty_libraries()` | The loaded Liberty libraries, compiled: a `std::shared_ptr<const le::liberty::CompiledLibraries>` (`<le/liberty.hpp>`) of cells, pins, arcs and tables to look values up in, in SI. Immutable, and readable after the view ends. Made again, by whoever asks first, only after a library changes. |
| `schematic_layer_visible(layer)`, `schematic_layer_selectable(layer)` and their `set_` forms | The rows of the Layers panel for the schematic window, a `le::SchematicLayer` each. |
| `view()` | A `le::ViewState`: the open Abstract or Layout, the visible dbu area, the scale (pixels per dbu), the viewport's pixel size and its `le::ViewFlip`. |
| `open_abstract(design)`, `open_layout(design)` | Opens one view of a Design, closing the other, and makes it the current Abstract or Layout. Changing the view clears the selection and rulers. |
| `fit_view(padding_px)`, `fit_rect(rect, padding_px)` | Fits the open view's boundary, or a dbu rect, into the viewport: when it first gets a size, if it has none yet. |
| `zoom(factor, x_px, y_px)`, `pan(x_factor, y_factor)`, `set_view_flip(flip)` | As `le_zoom`, `le_pan` and `le_set_view_flip`. |
| `rulers()` | Every `le::Ruler` (dbu points, and whether it's finished), the one being drawn last. |
| `add_ruler(points)`, `finish_ruler()`, `clear_rulers()` | Adds a finished ruler (at least 2 points), finishes the one being drawn, or removes them all. |
| `read_lef(path, library)`, `read_def(path, library)`, `read_verilog(files, netlist, library)`, `read_db(path, with_session)` | Read a file, as the Tcl commands do. A read is part of the open undo step and tells mutation listeners `everything`. |
| `read_def_placements(path, layout)` | Sets each Placement of `layout` (the current Layout if invalid) that a placed DEF component names to the component's status, location and orientation, reading only DESIGN, UNITS and COMPONENTS. Fails, changing nothing, if the DEF is of another design, has no COMPONENTS, or an update is refused. A component with no placement is skipped; one placing another cell or with an unrecognized orientation is left out. Returns a `le::DefPlacementsReport` (how many changed, unmatched components, cell mismatches, invalid components); recorded like any edit, so mutation listeners see each changed Placement. |
| `read_spef(path, options)`, `write_spef(path, corner)` | Read a SPEF file into the `NetParasitics` of an RC corner (`le::SpefReadOptions`: corner name, scales, instance path), returning a `le::SpefReport`, and write a corner's (the only one's if left out). See `docs/PARASITICS.md`. A read is undoable, like any edit. |
| `write_lef(path, abstracts, library, layers)`, `write_def(path, layout)`, `write_db(path, with_session)`, `write_verilog(path, schematic, empty_modules)`, `write_verilog_stubs(path, library)` | Write one; leaving out the Abstracts, Layout, Schematic or Library means the current one, as in Tcl. |

**Report tables.** A `le::ReportTable` holds a check's results for the
Reports panel and CSV: a name (unique, used as its file name), a
description, a `source` label naming your check, `columns`
(`le::ReportColumn`: name, `le::ReportColumnType` STRING/INTEGER/REAL, units)
and `rows` (`le::ReportRow`: a status such as `pass`, `fail`, `review` or
`error`, and one cell string per column). They live in the session only:
`write_db` doesn't save them. Make one with `create_report_table(data)`, or
with `replace_report_table(data)` to replace the table of the same name;
`delete_report_tables(source)` deletes every table of a source, and
`write_report_csv(directory, tables)` writes `<name>.csv` files (every
table if `tables` is empty). All three are on `WriteView` and undoable.

```cpp
le::ext::WriteView view = ctx.write("my_ext_check");
view.delete_report_tables("my_ext");
le::ReportTableData table{.name = "unplaced", .source = "my_ext",
                          .columns = {{.name = "cell"}, {.name = "area", .type = le::ReportColumnType::REAL, .units = "um2"}}};
table.rows.push_back({.status = "fail", .cells = {"u1", "12.5"}});
view.replace_report_table(std::move(table));
```

The ones that can fail return `std::expected<void, std::string>`. A file
read or write also logs what it reports, as the Tcl commands do, so there is
no need to log its error again. Reading a large file holds the session's
lock for as long as it takes, as `read_def` in Tcl does.

```cpp
le::ext::WriteView view = ctx.write("my_ext_show " + name);
if (!view.read_def(path, "top"))
{
    view.fail();
    return false; // read_def logged why
}
if (const auto placement = find_placement(view.root(), name))   // your own lookup
{
    view.clear_selection();
    view.select(*placement);
    view.fit_rect(placement_bbox(view.root(), *placement), 20);
}
```

**State.** Keep per-session state in `data<T>()`, never in globals or
statics. `le_shell` and the `le_tcl` module each link their own copy of your
extension, so a global would exist twice and the two copies would diverge.
State is per extension and per type: `data<State>()` in `my_ext` and in
`other_ext` are different objects. To reach another extension's state, use
`ctx.other("other_ext")->with_data<State>(...)`: usually inside that
extension's own C++ API (`other_ext::Thing::of(ctx)`), so callers don't
depend on its state's types. Its thread rules still apply: state it shares
between threads goes through `with_data<T>()`.

Your code runs on three threads: overlays on the render thread, GUI
callbacks on the GUI thread, and Tcl commands, settings and mutation
listeners on the console thread. The session lock doesn't cover your state
(GUI callbacks don't take it), so state more than one of them uses goes
through `with_data<T>()` everywhere, as the full template's `State` does:

```cpp
ctx.with_data<State>([](State &state) { state.show_origin = !state.show_origin; });
const bool show = ctx.with_data<State>([](const State &state) { return state.show_origin; });
```

### Being told when the database changes

Register a mutation listener to hear about every change to the database,
whoever made it (a Tcl command, a GUI edit, another extension, undo):

```cpp
void on_mutation(le::ext::ExtensionContext &ctx, const le::ext::MutationEvent &event)
{
    if (event.everything)
        return rebuild_everything(ctx); // a file read, link, or a very large edit
    for (const le::ChangeLogEntry &change : event.changes)
        if (change.klass == le::ChangeKlass::Route)
            ctx.data<State>().stale_routes.insert(change.index);
}

void le_ext_my_ext_register(le::ext::Registry &registry)
{
    registry.add_mutation_listener(&on_mutation);
}
```

- **When it's called:** after a change's lock is released, once per GUI
  edit or `WriteView`. A typed Tcl line or a `Transaction` is one call when
  it ends, however many edits it makes, unless something in it needs to
  know sooner: edits still waiting are delivered before an extension's
  command runs, before an `ExtensionContext` opens a view
  (`read()`, `write()`, `transaction()`, `current_*()`), and before Tcl
  reads a property an extension computes. So state your listener keeps is
  up to date in every view you open, even in the middle of a line. The
  exception is another thread (the GUI, the render thread, a thread you
  started) while a line runs: it isn't told of that line's edits until the
  console thread delivers them.
- **Where it runs:** on the thread that made the change, with no lock held,
  so it may `read()` and `write()`. Changes that don't touch the database
  (selection, the view, visibility) aren't reported.
- **Don't open a view inside `with_data<T>()`** if your listener uses the
  same `T`: delivering the edits would wait for the lock you hold.
- **What it gets:** `event.changes` lists each create, update and delete in
  order, as `le::ChangeLogEntry`: the class (`klass`), what happened (`op`),
  the object's `index`/`generation`, and its owner at the time (`parent`).
  A deleted object no longer exists by the time you're called. When
  `event.everything` is set, the list is empty; treat everything as changed.
- **Your own edits:** changes you (or another listener) make during the
  call aren't reported back to listeners, so updating your own classes in
  response doesn't loop. A change another thread makes meanwhile comes in a
  following call.
- **Undo:** your edits join the undo step of the change you were told
  about, through `write()`, `write(label)` or `transaction(label)` alike,
  so one `undo` reverts both and one `redo` replays both. A failed
  `write(label)` or `transaction(label)` rolls back only your edits. An
  undo or redo is reported with `event.replay` set, and so is what a
  failed command or `Transaction` did and had rolled back: update your own
  state (`data<T>()`), but don't edit the database, since your edits are
  already replayed or rolled back with it. A change that wasn't recorded (a `write()` with no
  step open) has no step to join, so your edits aren't recorded either.
- **Edits through a mutable `Root` pointer:** these are reported only if
  you call `root.note_<type>_changed(id)`; the generated
  `create_`/`update_`/`delete_` calls always are.
- **Or read the change log yourself.** A listener suits state that must
  follow every edit, and is the place to start: mark what a change makes
  stale, or update it. An extension that works only when asked, and needs
  what changed since its last run, can keep a sequence number instead and
  register nothing:

  ```cpp
  const le::ext::ReadView view = ctx.read();
  const le::ChangeLog &log = view.root().change_log();
  if (!log.covers(state.seen))   // too much has changed since to list
      start_again(state, view);
  else
      log.for_each_since(state.seen, [&](const le::ChangeLogEntry &change) { note(state, change); });
  state.seen = log.end_sequence();
  ```

  It costs nothing between runs, and can't miss an edit on any thread, as
  it reads the log under the view it answers from. But it sees every change
  alike: its own edits, other listeners', and undos, with no `replay` to
  tell them apart.
- Connectivity across hierarchy: `ReadView::connectivity`,
  `le::FlatConnectivity`, `le::ConnectivityOptions` (added in 0.3, without
  a version bump: it can't break an extension).

### Connectivity across hierarchy

A Schematic is stored once per Design, so one electrical net is several
(occurrence, Net) segments: `w3` in the top, `out` in `u_mid1` and `in` in
`u_mid2`. `ReadView::connectivity(top)` joins them, once, for a top
Design:

```cpp
const auto flat = ctx.read().connectivity(top_design).value();  // std::shared_ptr<const le::FlatConnectivity>
const le::FlatConnectivity::Index net = flat->net(occurrence_of_a_net);  // any segment of it
for (le::FlatConnectivity::Index pin : flat->net_pins(net))
{
    const le::FlatConnectivity::Pin &leaf_pin = flat->pins()[pin];  // direction, use, its leaf
    const le::OccurrenceOf<le::PinId> where = flat->pin_occurrence(pin);
}
```

- **What's in it:** hierarchical occurrences (`hiers()`, the top first),
  leaf occurrences (`leaves()`, each with its Design and pins), leaf pins, the top Schematic's ports, and
  merged nets: `segments(net)`, `net_pins(net)`, `net_ports(net)`, and a
  canonical segment. Every one is a dense index, so you can keep arrays
  alongside; `hier`/`leaf`/`pin`/`net`/`port` map
  occurrences (paths from the top's Schematic) to live indices, and
  `path`/`leaf_occurrence`/`pin_occurrence`/`segment_occurrence` back.
  In a loop over one occurrence's Nets, `net(hier, net_id)` needs no path.
- **Order:** `hiers()` is breadth first. After a build, an occurrence's
  leaves are consecutive in `leaves()` and its children in `hiers()`, each
  in its Schematic's order of Instances, and a leaf's pins are always
  consecutive in `pins()`.
- **Leaves:** an Instance of a Design with no Schematic, or one with no
  Instances, or a placeholder. `connectivity(top, {.leaf_designs = {...}})`
  stops at more (a macro, or a cell with a gate-level netlist); each leaf
  set is a separate snapshot.
- **Inside a check:** an edit check has a `Root` and no view.
  `le::same_net(root, a, b)` says whether two segments are one net without
  building anything; `le::port_net(root, port)` and `le::net_ports(root, net)`
  give the Net a Port is on, by its name when it has none of its own.
- **Joined nets:** Verilog's `assign y = a` keeps both Nets and sets
  `y`'s `joined_to` to `a`; they are segments of one net.
- **Non-default rules and shields:** a Net's `non_default_rule` is the rule it
  is routed with, and `shield_nets` names the nets to shield it with. They
  belong to that Net alone, so check every segment of a merged net. A Route
  read from a DEF holds both (the names in `shielded_by`) until `link` moves
  them to the Net, and keeps them if the Net's Routes have different ones:
  `le::routing_rule(root, route)` and `le::routing_shield_nets(root, route)`
  give what applies.
- **Wire widths:** `le::wire_width(root, wire, width_index)` gives a segment's
  or via's width. Index 0 is the wire's default: the layer's width in its
  net's rule, in its `taper_rule` if it `is_taper`, else the layer's own.
  In a loop over one wire, get `le::wire_default_width(root, wire)` once and
  use `le::wire_width(wire, width_index, default_width)`. Don't keep either:
  they change with the net's rule. A `le::WireBuilder` for regular wiring
  needs `le::default_routing_width` as its default. A route's Shapes (a
  diagonal segment, say) keep the width they were read with.
- **Canonical segment:** the highest one. Among several in one Schematic,
  a Port's Net, then the first by Net name. Name a net this way wherever two tools must
  agree, as `NetParasitics.net` does (`docs/PARASITICS.md`).
- **Schematics only:** connectivity comes from Schematics (Instances, Pins,
  Nets, Ports), never Layouts or Placements; map a leaf to its Placement
  yourself.
- **Pins:** direction and use are the Pin's own, else the same-named
  Terminal's of the leaf cell's Abstract (a cell has no Schematic), else
  its Schematic's Port's.
  A net is a supply (`Net::supply`) when a segment Net, top Port or leaf
  pin is POWER or GROUND.
- **Cost and lifetime:** built on first use, then patched as each write
  ends: a resize, a pin reconnected, a cell or Net added, removed or
  renamed costs about the size of the edit. An edit of a cell's Abstract or
  Terminals takes one pass over the leaves. What changes how segments
  merge (a Port, a Net joined to another, a hierarchical Instance or Pin, an edit in a Schematic
  placed more than once), a read or `link`, or a leaf Design gaining a
  Schematic makes the next call rebuild it (for a million flat cells
  0.1 s on many processors, 0.5 s on one). What you get is a snapshot: it never changes and needs no view, so read it from any
  thread.
- **Avoiding a copy:** a snapshot is patched in place only when nobody
  else holds it. One still held when a write ends is copied whole before
  the next read patches it: at a million cells, about 150 MB each
  time. So:
  - Fetch it when you need it and let the `shared_ptr` go before anything
    writes. Never keep it in extension state (`data<T>()`), a member, or
    a lambda's capture; fetching again is cheap.
  - Inside a write, call `connectivity(top)` on that `WriteView` (it
    includes the view's own edits so far) in an inner scope that ends
    before the view, `write(label)` or transaction does:

    ```cpp
    le::ext::WriteView view = ctx.write("resize");
    {
        auto flat = view.connectivity(top).value();
        // choose edits from *flat, make them through view
    }   // dropped here, so the write's end patches it in place
    ```
  - Don't keep one fetched through a `ReadView` while you then write,
    and drop it before a mutation listener returns.
  - To follow changes between refreshes, keep `version()` (a number) and
    your own arrays by its indices, not the snapshot (below).
- **Stable indices and changes:** a patch appends new leaves, pins and
  nets and leaves removed ones in place (`removed`, unconnected), so an
  index keeps naming the same object; a pin moves to a new slot when its
  Instance gains or loses a Pin. `net_pins(net)` is in no order. Keep
  `version()` and ask a later snapshot `changes_since(version)` for the
  nets, leaves and pins added, removed or changed since; `all` means it
  was rebuilt (every index may have moved) or the version is too old.
- **Tcl:** `get_pins -leaf -of net:...`, `get_nets -connected -of net:...`,
  and a net's `.canonical_net` and `.segments`, from the current
  Schematic's Design.

### Computed properties

A value that changes too often to store (a load, a slack, a count) can be a
property worked out each time it's read:

```cpp
registry.add_property<le::InstanceId>(
    {.name = "my_ext_pin_count", .description = "How many pins the instance has"},
    [](const le::ext::ReadView &view, le::InstanceId id) -> le::ext::ComputedValue
    { return static_cast<int64_t>(view.root().get_instance_pins(id).size()); });
```

A getter that reads your extension's own state takes its `ExtensionContext`
first, on the session being read. Here a mutation listener (or a Tcl
command) keeps `State::loads` up to date, and the property looks it up:

```cpp
registry.add_property<le::NetId>(
    {.name = "my_ext_load", .description = "The net's load"},
    [](le::ext::ExtensionContext &ctx, const le::ext::ReadView &, le::NetId id) -> le::ext::ComputedValue
    {
        return ctx.with_data<State>([&](const State &state) -> le::ext::ComputedValue
        {
            const auto found = state.loads.find(id);
            if (found == state.loads.end())
                return std::monostate{};
            return found->second;
        });
    });
```

A Design has one Schematic however often it's instantiated, so `pin:u1/a/Y`
and `pin:u2/a/Y` are the same `PinId`. A getter whose value differs between
them (a slack, an arrival) takes a `const le::Occurrence &` last, which says
which one is being read:

```cpp
registry.add_property<le::PinId>(
    {.name = "my_ext_slack", .description = "The pin's slack"},
    [](le::ext::ExtensionContext &ctx, const le::ext::ReadView &, le::PinId id, const le::Occurrence &occurrence) -> le::ext::ComputedValue
    {
        return ctx.with_data<State>([&](const State &state) -> le::ext::ComputedValue
        {
            const auto found = state.slacks.find(le::OccurrenceOf<le::PinId>{id, occurrence});
            if (found == state.slacks.end())
                return std::monostate{};
            return found->second;
        });
    });
```

- **The occurrence:** the Instances walked to the object from the current
  Schematic (`view.current_schematic()`), the same ones its token names, so
  `get_pins -filter {.my_ext_slack < 0}` returns only the occurrences that
  fail. It's empty for an object of the current Schematic, of one it
  doesn't reach, or of a class other than Instance, Net, Port, Pin, NetBus
  and PortBus. When the reader names no occurrence (the Properties panel,
  or an id alone in C++), it's the one the object's token shows: the
  shortest path. Take it only if you use it: it's worked out on every read.
- **Where it shows:** `get_properties` (`get_properties $inst
  .my_ext_pin_count`, and in every property's dict), `report_properties`,
  the Properties panel and its CSV, `ReadView::properties`/`property`, and
  `-filter {.my_ext_pin_count > 2}` on `get_<type>s`. Tcl scripts sort by
  it as by any property (`lsort -command` over `get_properties`). It's read
  from the object itself: a filter or property path can't reach it after a
  hop (`.instance.my_ext_pin_count`).
- **Its value:** `ComputedValue` is `std::monostate` (no value: left out of
  the property list, `{}` from `get_properties`, never matching a filter),
  `int64_t`, `double`, `std::string` or `bool` (shown as `true` or
  `false`). `PropertyInfo::unit` `DBU`/`DBU2`
  marks an integer length or area in database units, shown and compared in
  microns or square microns.
- **Naming:** lowercase letters, digits and underscores. On a class you
  don't own (a core class or another extension's) the name starts with
  your prefix in snake_case and an underscore. A name the class already
  has, or one without the prefix, is refused with a warning and
  `add_property` returns false.
- **Cost and threading:** the getter runs on every read - once per object a
  filtered search considers - on whichever thread reads (the console, the
  GUI), under that reader's lock, with its view. It must only read (`view`
  and your own state, through `ctx.with_data<T>()`) and should be cheap:
  keep anything expensive in that state, updated by a mutation listener,
  and look it up.
- **Locks:** the reader already holds the session's lock, so a getter never
  calls `ctx.read()`, `ctx.write()`, `ctx.transaction()` or
  `ctx.current_*()`: use `view`. And since a getter waits for your state
  while holding that lock, don't open a view inside a `with_data<T>()`
  callback on the same state anywhere else: the two would wait for each
  other. Open the view first, or copy what you need out of the callback.

## Database classes

`schema_ext.py` adds classes to Layout Engine's database. They become
ordinary database classes: pools and `<Type>Id` handles, parent/child
navigation, delete cascades, undo, the change log, `.led` files, the
property viewer, and generated `get_`/`create_`/`update_`/`delete_<type>`
Tcl commands with help. [Schema syntax](SCHEMA.md) lists every field type and
option, with examples of enums and embedded structs.

```python
from codegen.schema import Field, Klass

VERSION = "0.1.0"   # this schema's version, separate from the package's

def extend(schema):
    schema.classes.append(Klass(
        name="MyExtNote",
        description="A note on a library",
        fields=[
            Field(name="library", description="Its library", type="Library", parent="my_ext_notes"),
            Field(name="text", description="The text", type="str", example="hi"),
        ],
    ))
```

- **Names:** every class starts with your prefix (`MyExt...`), and no
  class or generated name may collide with another class's.
- **Examples:** every field `create_<type>` takes a value for needs an
  `example`: a scalar, an enum value's name (`"OUTPUT"`), a dict of an
  embedded struct's fields (`{"x": 100, "y": 200}`), or one element of a
  list. A list of plain values (`str`, enum, number, `bool`)
  takes a Tcl list on `create_<type>`/`update_<type>` (`-tags {a b}`;
  `update_<type> -tags {}` clears it). It must differ from the value the field has when left out (its
  `default`, else 0, `""`, `False` or the enum's first value). The build
  fails on a missing one, and generates tests from them (see
  [Testing](#testing)).
- **Defaults:** `default=` on a single `str`, `bool`, number, physical
  quantity (in SI) or enum (by value name) field is what it holds when
  left out: the `<Type>Data` member's initializer, and the value
  `create_<type>` gives an omitted flag, which makes the flag optional.
  A `dbu` field can't have one (it would be in database units); make it
  `is_optional=True` instead. An `is_optional=True` field without a
  default is left unset when its flag is omitted, a `bool` included.
- **Names:** `index=True` on a `str` field makes it unique across the
  database and the class's Tcl id (`my_ext_tag:NAME`). With
  `unique_per_parent=True` too, it's unique within the one parent:
  `create_<type>` refuses a sibling with the same name, and
  `get_<type>s -of <parent> NAME` finds it. Under a `Layout`, `Abstract`
  or `Schematic` the Tcl id is `my_ext_marker:NAME`, resolved in the
  current one. Under any other parent with a name-based id it is
  `my_ext_clock:PARENT/NAME`, PARENT being the parent's own id without
  its prefix, so it nests (`my_ext_clock:LIB/SCENARIO/CLK`); under a
  numerically named parent it stays numeric. A numeric token
  (`my_ext_clock:<N>`) always resolves too.
- **A current object:** `has_current_access=True` on a class of yours
  generates `current_<type> ?id?` in Tcl and `current_<type>()`/
  `set_current_<type>(id)` on the views, makes `get_<child>s` without
  `-of` default to the current one's children, and lets a child's
  `my_ext_clock:NAME` resolve within it (`PARENT/NAME` still works; ids
  are always returned in full). The current object isn't saved with the
  session. A parented class's own `get_<type>s` without `-of` gives just
  the current one; a root-level class's (no parent) lists every object,
  current or not.
- **Session-managed classes:** `undoable=False` on a class keeps its
  creates, updates and deletes out of undo history: they're validated and
  reported to mutation listeners as usual, but `undo` skips them (it
  undoes the step before) and a failed step's rollback leaves them. Use it
  for data you import or compute (libraries, results) instead of
  `unrecorded_root()`, which skips validation and listeners too. Its
  parents and children must be `undoable=False` as well. With
  `persistent=False` too, it never reaches a `.led` file: a design saved
  with only such objects opens in a build without your extension.
- **Edit control:** `tcl_create=False`, `tcl_update=False` or
  `tcl_delete=False` leaves out that generated Tcl command (the C++
  `WriteView` op stays); `read_only=True` on a field leaves out its
  `update_<type>` flag (C++'s `<Type>Changes` keeps it).
- **Checks:** register your own rules for your classes in your register
  function; each runs before the edit changes anything, from C++ or Tcl,
  and a message refuses it:
  ```cpp
  registry.add_create_check<le::MyExtClockData>([](const le::Root &, const le::MyExtClockData &data) -> std::optional<std::string>
      { return data.period > 0 ? std::nullopt : std::optional<std::string>("a clock's period must be positive"); });
  registry.add_update_check<le::MyExtClockData, le::MyExtClockChanges>(check_update); // (root, before, changes)
  registry.add_delete_check<le::MyExtClockId>(check_delete);                          // (root, id)
  ```
  A delete check runs for each object asked for, not for those a cascade
  deletes with it.
- **Batch create:** `view.create_<type>_batch(std::vector<<Type>Data>)`
  creates every item as one all-or-nothing edit, checked like
  `create_<type>`, returning their ids. It logs one change-log entry
  (`ChangeOp::BULK`, naming the class but no object) instead of one per
  object, and an undoable class records it as one undo step: use it for
  thousands of objects or more.
- **Classes you don't own are read-only.** You can't add, change or
  remove fields of core classes or another extension's classes. Keep
  per-object data in a class of your own with `parent=` on theirs. The
  parent's child list (`Library.my_ext_notes`, `get_library_my_ext_notes`)
  is generated for you, because a child list isn't stored. When the parent
  is a class of your own, declare the list on it yourself
  (`Field(..., is_list=True, is_child=True)`): see
  [A parent](SCHEMA.md#a-parent).
- **Owning shapes:** a class of yours can own `Shape`s - geometry that
  works with everything Shape-based (drawing, `shape_*`
  commands, snapping). Declare the list on your class with `owner=True`:
  `Field(name="shapes", description="Its shapes", type="Shape",
  is_list=True, is_child=True, owner=True)`. Layout Engine adds the matching owner option to `Shape`
  (named after your class, `my_ext_marker`) without changing Shape's own
  fields. Create your shapes as any owner's:
  `view.create_shape({.owner = le::ShapeOwner::my_ext_marker(marker), ...})`,
  or `create_shape -my_ext_marker <token> ...` in Tcl. Deleting your object
  deletes its shapes, undoably.
- **Drawing them:** give a class that owns shapes and has a `Layout`
  parent a `render=`:

  ```python
  from codegen.schema import Purpose, Render

  Klass(name="MyExtMarker", ...,
        render=Render(purpose=Purpose(name="MY_EXT_MARKER", label="myExtMarker",
                                      description="my_ext's markers", has_selectable_objects=True)),
        fields=[Field(name="layout", description="Its layout", type="Layout", parent="my_ext_markers"),
                Field(name="shapes", description="Its shapes", type="Shape", is_list=True, is_child=True, owner=True)])
  ```

  Its shapes draw in the Layout view on the purpose's own row (whatever
  their layers), which the Layers panel lists with visibility and
  selection toggles. They're kept up to date incrementally as they're
  edited. A click on any of an object's shapes, or a rubber band around
  one, selects the object itself (a `le::RenderedObject`), which the
  Properties panel shows; `get_selection` gives its token
  (`my_ext_marker:...`) and `select` takes one, so a Tcl command can act on
  what the user picked: `my_ext_assign -markers [get_selection]`. In Edit
  mode, Move moves every shape of each selected object and Delete deletes
  the object (its `delete_<type>`), each one undo step; Resize works on
  shape pieces only. Without
  `has_selectable_objects=True` nothing on the purpose can be selected,
  and it has no selection toggle. The purpose's name and
  label start with your prefix. `render=` isn't stored data, so adding it
  doesn't change your schema version. For a class with many objects per
  layout, pass `Render(..., tiled=True)`: its objects are split into
  spatial tiles of about 2000, like routes, so an edit redraws only the
  tiles it touches. To draw shapes by their layer instead, pass
  `Render(..., per_layer=True)`: each shape goes in the purpose's column of
  its layer's row, like a route, so it's shown, hidden and made selectable
  with its layer as well as with the purpose. A shape with no layer, or a
  layer the technology doesn't have, still draws on the purpose's own row.
  To label each object, as placements show their names, pass
  `Render(..., label_field="name")` naming one of your class's `str`
  fields: the label is drawn on the object's shapes, once per row they
  draw on, sized like a pin's within the Settings panel's label size
  limits, and hidden with that row. An empty value draws no label.
  To choose its look, pass `outline_color` and `fill_color` as `(r, g, b)`
  or `(r, g, b, a)` and `fill_pattern` as one of `NONE` (flat),
  `DIAGONAL_STRIPES_NE`, `DIAGONAL_STRIPES_NW`, `BRICK`, `DOTS` (drawn in
  the outline color) or `CROSS` (an X across each shape, no fill):

  ```python
  Render(purpose=..., outline_color=(255, 170, 0), fill_color=(255, 170, 0, 60),
         fill_pattern="DOTS")
  ```

  Set only one color and the other takes its red, green and blue (the fill
  translucent); set neither and the row takes the next palette color. A
  fill alpha of 0 draws outlines only. Colors style the purpose's own row;
  `per_layer` columns keep their layer's color, but take `fill_pattern`.
  The user's color from the Layers panel still overrides yours.
- **Shared numeric arrays:** `Field(..., is_list=True, shared_array=True)`
  on a list of `float`, `double`, `unsigned int`, `dbu` or a physical
  quantity (`time`, `capacitance`, ...) stores it as a
  `le::SharedArray<T>`: one pointer, immutable and reference-counted.
  Copying the object, or the array, shares the elements, so a table many
  objects use lives once in memory, and a copy you keep after your view
  closes (`le::SharedArray<double> held = obj->values;`) can be read on
  any thread without the lock and never changes: an update stores a new
  array. Build one from a `std::vector` or `std::span`; read it like a
  `const std::vector` (`size()`, `[]`, iteration, `std::span<const T>`).
  Tcl takes and returns a list (`report_properties` shortens one longer
  than ten numbers), and `.led` files store it like any list, so turning
  it on or off needs no `VERSION` bump.

  When to use it: many objects hold the same values (a lookup table used
  by every cell), code keeps the array after its view closes (an engine
  reading without the lock), or the data is written once and read many
  times. The gain comes from sharing, not length, and sharing isn't
  automatic: build one array and pass that same value to each create.
  ```cpp
  const le::SharedArray<double> table{0.01, 0.05, 0.2};
  for (const std::string &name : names)
      view.create_my_ext_arc({.library = lib, .name = name, .delays = table}); // one copy in memory
  ```
  Each `std::vector` or Tcl list passed in makes its own array, even with
  equal values. Measured with 1M objects holding 32 doubles each:

  | | heap bytes per object | time to build or copy |
  | --- | ---: | ---: |
  | `std::vector`, each object its own array | 280 | 150 ms |
  | `SharedArray`, each object its own array | 272 | 157 ms |
  | `std::vector`, copies of 1000 tables | 280 | 133 ms |
  | `SharedArray`, copies of 1000 tables | 8 | 6.8 ms |

  Unshared, it saves about 8 bytes per object, at any length, and builds
  about 5% slower. Every update stores a whole new array (there is no
  `push_back` or element assignment), and every copy changes an atomic
  count, so keep a plain list for data edited element by element.
- **Session-only classes:** `Klass(..., persistent=False)` keeps a class
  out of `.led` files: `write_db` doesn't save its objects, and it isn't
  part of your schema's history, so adding or changing it needs no
  `VERSION` bump or migration. Mark the embedded structs and enums only
  it uses the same way. A persistent class can't store one (the build
  fails), though it may list one as children.
- **History:** the build writes `schema_history/<VERSION>.json` beside
  `schema_ext.py`. Commit it. Changing the schema without bumping
  `VERSION` fails the build, as for core. While a version is not yet
  committed or released, delete its snapshot and rebuild to re-record it
  instead.
- **Migrations:** once a version has shipped, changing the schema means
  bumping `VERSION` and adding a migration, so files written by the old
  version still load. Draft it with `le makemigration my_ext --name
  what_changed` (your extension added with `--path`). It diffs your newest
  snapshot against `schema_ext.py`, asks about renames, and writes `migrations/NNNN_what_changed.py`, recording the
  core schema version it was written against (`depends_on_core`). Review
  it, then build. The rules:
  - your ops may only change your own classes;
  - when loading a file, each of your migrations runs right after the core
    migration it depends on, so the names it uses are the ones it was
    written against;
  - a core migration that renames a class you refer to carries your data
    along: the build names the `schema_ext.py` line to update, and no
    migration of yours is needed.
- **Files:** a `.led` file records each extension it holds objects of,
  with its package and schema versions. A build without that extension, or
  with an older schema of it, refuses the file and names what's missing. A
  file holding none of your objects doesn't mention you, so it opens
  anywhere.
- **Golden files:** keep a `.led` file per schema version and load them
  all in your tests (old ones go through your migrations), as the full template's `EverySchemaVersionsGoldenFileStillLoads`
  does, so a later change that breaks old files fails your CI.

## Drawing on the design view: `<le/extension_overlay.hpp>`

An overlay draws with Blend2D on the design view, after Layout Engine's own
(selection, rulers, cursor), whenever the view is drawn. Register it from
your core sources, so it also draws in `le_tcl`'s image exports:

```cpp
#include <le/extension_overlay.hpp>

void draw_marker(le::ext::OverlayContext &ctx)
{
    const BLPoint p = ctx.to_pixel(le::Point{0, 0}); // dbu -> pixels
    ctx.canvas().set_stroke_style(BLRgba32(0xFFFFC040));
    ctx.canvas().stroke_circle(p.x, p.y, 8.0);
}

void le_ext_my_ext_register(le::ext::Registry &registry)
{
    registry.add_overlay(draw_marker);
}
```

- `OverlayContext` gives the canvas, `to_pixel`, `scale()`,
  `visible_area()` (dbu), `width()`/`height()`, `root()`, `data<T>()`,
  `with_data<T>()` and `current_layout()`: the Layout on show, which is what
  to check before drawing something that belongs to one.
  `to_pixel` follows the view's mirror (`set_view_flip`), so map every
  point through it rather than computing pixels from `scale()` yourself.
- It runs on the render thread with the session locked for reading: read
  `root()` and your state, but don't call `le_*` functions or
  `read()`/`write()`. Read state that a GUI callback or Tcl command
  changes with `with_data<T>()`. It runs on every mouse move, so keep it
  quick.
- The canvas's state is restored after each overlay, so one can't affect
  the next.
- The view redraws on database changes and view changes. When only your
  own state changed (`data<T>()`), call `request_redraw()` on an
  `ExtensionContext` or `ExtGuiContext`.

## GUI: `<le/extension_gui.hpp>`

`GUI_SOURCES` define one more function, which adds windows and Extensions
menu items. Draw with Dear ImGui (`<imgui.h>`):

```cpp
#include <le/extension_gui.hpp>
#include <imgui.h>

namespace
{
    void draw_window(le::ext::ExtGuiContext &ctx)
    {
        if (const le::ext::ReadView view = ctx.read(); view.valid())
            ImGui::Text("Libraries: %zu", view.root().get_library_ids().size());
        if (ImGui::Button("Add one"))
            ctx.run_tcl_command("my_ext_add_thing");
    }
}

void le_ext_my_ext_register_gui(le::ext::GuiRegistry &registry)
{
    registry.add_window({.title = "My Ext", .dock = le::ext::Dock::RIGHT, .draw = draw_window});
    registry.add_menu_item({.label = "Do it", .action = [](le::ext::ExtGuiContext &ctx) { ctx.run_tcl_command("my_ext_do_it"); }});
}
```

- **Windows** dock `LEFT`, `RIGHT`, `BOTTOM` or `CENTER` (a tab beside the
  design view) in the default layout, get a close button, and are listed in
  the Window menu with the core panels. Whether each is open is saved with
  the window layout; `open_by_default = false` starts one closed.
- **Menu items** go in your extension's own submenu of the Extensions menu
  (Extensions → my_ext → Do it).
- **Toolbar buttons** (`add_toolbar_button`) follow the core ones in the
  design view's toolbar, in the modes you choose (`TOOLBAR_SELECT`,
  `TOOLBAR_EDIT`, `TOOLBAR_RULER`, `TOOLBAR_EXTENSION_MODES`; all by
  default). Give `mode` an extension mode's name to show one in that mode
  only.
- **Shortcuts** (`add_key_binding`: an `ImGuiKey` plus Ctrl/Shift/Alt)
  work while the mouse is over the design view and no text field has
  focus. Keys Layout Engine uses (Z F D S E R M, 0-9, the arrows, Escape,
  Delete, with any modifiers) are refused, and so is a combination another
  extension took first; each refusal is logged. Give `mode` an extension
  mode's name to make one live in that mode only; two such bindings in
  different modes may share a key.
- **Modes** (below) add a button to the mode column beside Select, Edit and
  Ruler, and take over the design view's clicks and drags while current.
- **Icons:** `le::Icon` is the built-in icon set, used for every core
  button: a toolbar button's or mode's `icon`, or
  `le::ext::icon(le::Icon::Move)` in your windows (an ImGui item, the font
  size unless you pass one; follow it with `ImGui::SameLine()` for a
  label). They're vector paths, sharp at any size, in the text color.
  For your own, draw an SVG sheet and pass it as `GUI_ICONS` (below).
- **Fonts:** `add_font(name, file, size)` adds a font for your
  windows, fetched with `ctx.font(name)`. Files are relative to your
  extension directory: list them under `resources` so the bundle installs
  them.
- **Settings:** register a section with `Registry::add_settings` (in
  `le_ext_my_ext_register`): a format `version` and `save`/`load`
  callbacks over `nlohmann::json` (the SDK provides it). It's saved in
  `settings.json` as `"extensions": {"my_ext": {"version": 1, ...}}`, and
  the Settings panel's Save/Load and unsaved-changes check include it. The
  callbacks run with the session locked: use only `ctx.with_data<T>()`
  (or `data<T>()` for state nothing else uses).
  `load` gets the version the section was written at, so migrating an
  older one is up to you. A build without your extension keeps your
  section as it was. `GuiRegistry::add_settings_panel` adds a collapsible
  section to the Settings panel to edit them.
- **`ExtGuiContext`** is valid for one draw or menu call:
  - `read()` never waits. It returns an invalid view while an edit holds
    the database, so keep what you need in `data<T>()` and draw that instead.
  - `run_tcl_command()` queues a command for the console, as if typed. It's
    the way to change the design from the GUI: the command shows in the
    console's history and is one undo step.
  - `data<T>()` and `with_data<T>()` reach the same per-session state your
    Tcl commands and overlays see; GUI callbacks don't hold the session
    lock, so use `with_data<T>()` for anything they share.
  - `is_busy()`, `selection_count()` and `selected_object(i)` (an
    `le::ObjectId`: a selected piece is its Shape or Wire) cover the rest.

### Modes

A mode has two halves. The core one, `Registry::add_mode` in
`le_ext_my_ext_register`, names it: Tcl's `set_mode my_ext_region` and
`get_mode` use the name (lowercase letters, digits and `_`, starting with a
letter, never `select`/`edit`/`ruler`; prefix it with your extension's),
its `description` is the design view's hint while it's current, and it
works without a GUI (`le_tcl`). The GUI half, `GuiRegistry::add_mode` with
the same name, adds the button and the mouse handling:

```cpp
// le_ext_my_ext_register:
registry.add_mode({.name = "my_ext_region", .description = "Drag a region to place into"});

// le_ext_my_ext_register_gui:
registry.add_mode({.name = "my_ext_region",
                   .label = "Region",
                   .icon = my_ext::icons::icon(my_ext::icons::Icon::Region),
                   .tooltip = "Drag a placement region",
                   .on_drag = show_preview,   // keep the rectangle in with_data<T>(); an overlay draws it
                   .on_release = add_region,  // run_tcl_command(...): in history, one undo step
                   .on_cancel = clear_preview});
```

While it's current the core leaves the left button in the design view to
you; pan, zoom, rectangle zoom (right drag) and the console keep working.
Each handler gets a `ModeEvent`: the point under the mouse and where the
press started, in dbu and (once a Technology is read) microns, whether a
release is a click (moved under 4 px), and Ctrl/Shift/Alt. `on_press`,
`on_drag` (when the mouse moves during a press) and `on_release` follow
one press; `on_cancel` ends one instead when Escape is pressed or the mode
changes. `on_hover` fires when the mouse moves without a press, and
`on_enter`/`on_exit` when the mode is chosen and left. Escape doesn't
leave the mode: the mode buttons, S/E/R and `set_mode` do. Change the
design with `run_tcl_command`, never `write()`, as everywhere in the GUI.
`ModeEvent` holds the raw point. To drop or drag a Placement where core
Move would land it, ask `context.read().snap_placement(id, wanted)`: the
location and orientation under the session's snap mode (SITE rows and
their legal orientations, the fin grid or the manufacturing grid), or the
mode you pass.

`GuiMode::cursor` (an `ImGuiMouseCursor`, default the arrow) is the mouse
cursor over the design view while the mode is current. A handler can
change it with `ExtGuiContext::set_cursor` (a hand over something
draggable, from `on_hover`) until `reset_cursor` or the mode is left.

A mode's GUI half is refused (and logged) unless the same extension
registered its core half.

### Your own icons: `GUI_ICONS`

`GUI_ICONS gui/icons.svg` generates `my_ext/icons.hpp` for your
`GUI_SOURCES` from an SVG sheet in the same form as Layout Engine's own
(`assets/icons/cad-icons-hairline.svg`): one `<symbol id="cad-NAME">` per
icon on a square `viewBox`, drawn with `<path>`s (`M L H V A C S Z`, plus
their relative forms) styled `stroke:currentColor;fill:none` or
`stroke:none;fill:currentColor` (convex fills only), optionally with
`opacity`; `stroke-width` on a `<g>` sets the line weight. `cad-place-region`
becomes `my_ext::icons::Icon::PlaceRegion`, and
`my_ext::icons::icon(Icon::PlaceRegion)` the `le::ext::IconRef` that a
mode's or toolbar button's `icon` and `le::ext::icon()` take, beside the
built-in `le::Icon`s. A sheet the generator can't read fails the build
with the reason.

## Tcl commands

Extension commands follow the same three layers as Layout Engine's own, so
they get `help`, `man`, tab completion and `TCL_COMMANDS.md` entries for
free.

1. **C++** (`TCL_SOURCES`): plain functions. Get the session with
   `le::ext::tcl_session()` from `<le/extension_tcl.hpp>`:

   ```cpp
   #include <le/extension_tcl.hpp>

   int my_ext_thing_count_cmd()
   {
       le::ext::ExtensionContext ctx(le::ext::tcl_session(), "my_ext");
       return my_ext::thing_count(ctx);
   }
   ```

2. **SWIG** (`TCL_SWIG`): declare them, including the header the wrapper
   needs:

   ```
   %{
   #include "my_ext/my_ext_tcl.hpp"
   %}
   int my_ext_thing_count_cmd();
   ```

   Keep parameters and results to plain C types (`int`, `double`,
   `const char *`, `bool`) and return status codes rather than throwing.
   A `bool` result is `true` or `false` in Tcl.

3. **Procs** (`tcl_procs`): the user-facing command. It parses flags, calls
   the `_cmd` function, raises Tcl errors, and registers its help right
   after its definition:

   ```tcl
   proc my_ext_thing_count {args} {
       if {[lsearch -exact $args "-help"] >= 0} {
           return "my_ext_thing_count \[-help\] - Returns how many things there are"
       }
       return [my_ext_thing_count_cmd]
   }
   register_command_help my_ext_thing_count \
       "my_ext_thing_count \[-help\]" \
       "Returns how many things the session has." \
       {
           {-help {type flag required 0 description {Show this usage message and return immediately}}}
       }
   ```

   An options entry is `{-flag {type T required R description {D}}}`, or
   `{<name> {...}}` for a positional argument. `type` is a label shown in
   help (`str`, `int`, `double`, `bool`, `flag`, `token`, `file`). A
   positional argument of type `file` also gets filename completion.

   Commands registered while `le_shell` sources your procs, and the
   commands codegen generates for your classes, are tagged as yours: `help`
   and `man` show them, and Layout Engine's own command reference
   (`docs/TCL_COMMANDS.md`, `generate_command_docs`) leaves them out. An
   optional fifth argument, a dict such as `{extension my_ext}`, sets the
   tag explicitly.

A command typed in the console is already one undo step, so a
`transaction()` inside it simply joins it.

Every command you register with `register_command_help` is all or
nothing, like Layout Engine's own: if it raises an error, every edit it
made is rolled back, while the script that called it keeps what ran
before. Helper procs you don't register aren't.

**Object tokens.** A command that takes an object should take the same
token a core command does (`layer:M1`, `net:VDD`, `design:lib/top`,
`shape:4294967296`, or one of your own classes'), and resolve it with
`resolve_token` on `ReadView` or `WriteView`. It follows the core
commands' rules: per-parent names within the current Abstract, Layout or
Schematic, a Schematic's objects also by Instance path (`net:u_mid/n3`),
`design:LIB/NAME` when several Libraries have that Design. The typed
form also fails on a token of another kind:

```cpp
int my_ext_net_fanout_cmd(const char *net_token)
{
    le::ext::ExtensionContext ctx(le::ext::tcl_session(), "my_ext");
    const le::ext::ReadView view = ctx.read();
    const std::expected<le::NetId, std::string> net = view.resolve_token<le::NetId>(net_token);
    if (!net)
        return -1; // net.error(): `unknown net "net:GND" - expected a net:<name> token`,
                   // or `expected a net token, got a layer token "layer:M1"`
    return my_ext::fanout(view, *net);
}
```

The untyped `resolve_token(token)` gives an `le::ObjectId`.

**Occurrences.** A Design has one Schematic however often it's placed, so
`u_mid/u_leaf` and `u_mid2/u_leaf` are one Instance. Its token still keeps
the placement its path named: `get_instances u_mid2/u_leaf` returns
`instance:u_mid2/u_leaf`, `get_instances **` one token per placement, and
what that object references is named in the same placement (the `.net`
of `pin:u_mid2/u_leaf/y` is `net:u_mid2/n_mid`; a Pin's token is its
Instance's plus its name). A `/` or `\` that is part of a name has a `\` before
it: `instance:u\/slash` is one Instance named `u/slash`, and `instance:u/slash`
is `slash` inside `u`. The second also finds the first when no path reads that
way. In C++ an `le::Occurrence` is the Instances
walked from the current Schematic, outermost first, and
`le::OccurrenceOf<IdT>` an object with one:

```cpp
const auto pin = view.resolve_occurrence_token("pin:u_mid2/u_leaf/y"); // {id, occurrence}
const auto net = view.property(pin->id, ".net", pin->occurrence);      // net:u_mid2/n_mid
const std::string token = view.format_token(pin->id, pin->occurrence);
for (const le::OccurrenceOf<le::NetId> &n : view.get_net_occurrences_by_path({}, "**/n_mid").value())
    ...; // once per placement
```

`properties(id, occurrence)` names references the same way, and every
netlist object (Instance, Net, Port, Pin and the bus classes) has a
`full_name` property: its token without the kind (`u_mid2/u_leaf/y`).
`-filter {.full_name =~ */ICG*}` compares it in each candidate's own
occurrence: per result in a path search (`get_instances ** -filter ...`),
the `-of` token's in a search under one (C++: the occurrence passed in
`<Type>Query::occurrence`). `full_name` also ends a path of hops
(`.pins.instance.full_name`), read in the occurrence each object was
reached in. Stored properties are the shared definition's in every
occurrence.

**References that keep their occurrence, and reference lists.** A
reference field to a netlist class (Instance, Net, Port, Pin, NetBus,
PortBus) with `occurrence=True` stores the occurrence its token named, an
`le::OccurrenceOf<le::PinId>`; `is_list=True` on a reference field to any
pooled class stores a `std::vector` of ids (or of occurrences, with both):

```python
Field(name="net", description="...", type="Net", occurrence=True, is_optional=True),
Field(name="pins", description="...", type="Pin", is_list=True, occurrence=True),
Field(name="notes", description="...", type="MyExtNote", is_list=True),
```

```cpp
const auto pin = view.resolve_occurrence_token("pin:u_mid2/u_leaf/a").value();
view.create_my_ext_probe({.library = lib, .pins = {{std::get<le::PinId>(pin.id), pin.occurrence}}});
```

In Tcl, `create_my_ext_probe -pins {pin:u_mid2/u_leaf/a pin:u_mid/u_leaf/a}`
takes a list of tokens (every one must resolve), and `get_properties`
reads each back in the occurrence it was set in (`pin:u_mid2/u_leaf/a`,
however the current Schematic's paths would name it otherwise). A
reference whose object, or an Instance of whose occurrence, is deleted
reads as unset (dropped from a list). `unset_elements=True` on a list lets an
element be unset (`{}` in Tcl, an invalid id in C++), for one that runs beside
other lists and has entries whose object isn't known: an unset or deleted one
then reads as `{}`, so that the lists stay in step. Such a field is a `-filter` and
property path hop (`.pins.name`, `.net.name == n1`), and what a path
reaches past one is named in the occurrence it stores (`.pins.instance`
gives `instance:u_mid2/u_leaf`, `.net.full_name` `u_mid2/n_mid`), and an
`-of` axis:
`get_my_ext_probes -of pin:u_mid2/u_leaf/a` finds the probes listing that
pin in that placement (C++: `<Type>Query::of_<field>` and `occurrence`).
An occurrence's path starts at the Schematic that was current when its
token was resolved; from another current Schematic it reads as the
object's shortest path. Both are saved in `.led` files; one whose object
or an Instance on its path is gone when the file is written is saved as
unset. Making an existing field `occurrence=True` reads an older file's
plain reference as one in the starting Schematic.

**Inverse lists.** `inverse="..."` on a plain, single reference (not a
list, not `occurrence=True`) adds a list of that name to the class it
references, holding every object whose reference names it. Core has
`Net.pins`, `Net.ports`, `Instance.placements` and `Design.instances`.

```python
Field(name="net", description="...", type="Net", is_optional=True, inverse="my_ext_probes"),
```

```cpp
for (le::MyExtProbeId probe : view.root().get_net_my_ext_probes(net)) { ... }
```

Root keeps it current on every create, update, delete, undo and redo, and
rebuilds it on load. It isn't stored, so adding one needs no version bump
or migration. The list is unordered and owns nothing: deleting the
referenced object deletes nothing else, and objects still naming it stay
in its list. In Tcl it's a property hop (`-filter {.my_ext_probes.name ==
p1}`) with a `<name>_count` property. On a class you don't own, start
the name with your prefix so it can't clash with a field core adds
later. Change such a field only through `update_`:
an edit through a mutable `get_` pointer bypasses the list.

**The escape hatch.** For a command SWIG can't express, such as one taking a
script or a callback, add `TCL_INIT` and define:

```cpp
void le_ext_my_ext_init_tcl(Tcl_Interp *interp)
{
    Tcl_CreateObjCommand(interp, "my_ext_raw", my_raw_command, nullptr, nullptr);
}
```

It runs once, when Tcl loads the `le_tcl` module.

**Names.** Start every command with your prefix's snake_case form. Don't
redefine Layout Engine's commands: it may work, because the last definition
wins, but it isn't supported.

## At run time

`le_shell` loads extensions from an index, `extensions.json`, which the
build writes. A bundle (`le bundle`) has its own beside `le_shell`, with
your procs, resources and license files (`LICENSE` and `NOTICE`, any suffix, at the top
of the extension, no manifest entry needed) under `ext/<name>/`.
`le_shell` uses the first of:
1. `-extensions <file>`
2. the `LE_EXTENSIONS_PATH` environment variable
3. the `extensions.json` beside the executable
4. the build directory's index

It refuses an index written for another Layout Engine version or API
version, or one that doesn't match the extensions compiled into it, and
names the problem. In a session, `$::le_extensions_index` shows which index
was used.

## Testing

`le test [name...]` builds and runs the named extensions' tests (all if
none named).
- **C++:** `TESTS` sources build into `<name>_tests`, each test reported as
  `<name>.<Suite>.<Test>`. They link every extension, so
  `le::ext::register_all()` works in them.
  Make sessions with `le::Session`, as the templates' tests do.
- **Generated:** an extension with database classes also gets
  `<name>_generated_tests`, built from the fields' examples:
  `<name>.GeneratedEditOps.<Class>_CreateDeleteUndoRedo` and one
  `<Class>_Update_<field>` per field (set it, undo, redo).
- **Tcl:** each `tcl_tests` script (`<name>.<script>`) runs through
  `le_shell`, with every extension loaded. It passes if the script
  finishes, and fails if it raises an error:

  ```tcl
  if {[my_ext_thing_count] != 0} {
      error "expected no things, got [my_ext_thing_count]"
  }
  ```

  `$::env(LE_LIBERTY_TEST_DATA_DIR)` is the directory of Layout Engine's small
  synthetic Liberty libraries (`sta_tt_0p9v_nldm.lib` and others with CCS, LVF,
  noise and several supplies) and `cells.v`, stubs of their cells. C++ tests get
  it from the CMake target `liberty`'s property of the same name. Neither is set
  with the prebuilt SDK, which has no tests' data.
- **Golden files:** an extension made from the full template has none, so
  its golden test skips until you write the first with
  `DISABLED_WriteGoldenFileForThisSchemaVersion`.

## What's public

Only these are the SDK. Anything else in Layout Engine may change in any
release without notice.
- `<le/extension.hpp>`, `<le/extension_tcl.hpp>`, `<le/extension_gui.hpp>`,
  `<le/extension_icon.hpp>` and `<le/extension_overlay.hpp>` (with Blend2D,
  which overlays draw with), and the headers `GUI_ICONS` generates
- `<le/parasitics.hpp>` (`le::ext::ParasiticsBuilder`) and
  `le::edit::check_net_parasitics`, for the core parasitics classes
  (`docs/PARASITICS.md`)
- `<le/global_route.hpp>` (`le::ext::GlobalRouteBuilder`) and
  `le::edit::check_global_route`, for the core `GlobalRoute` class
  (`docs/GLOBAL_ROUTES.md`)
- `<le/liberty.hpp>`: `le::liberty::CompiledLibraries` and what it holds;
  `build_files` and `load_libraries`, which load libraries as `read_liberty`
  does; `report_library`; `le::liberty::parse_file`, which reads a Liberty file
  (`.gz` too) through a `Visitor` of yours; and `le::liberty::Function`, a
  pin's Boolean expression. The core `Liberty...` classes are in
  `docs/LIBERTY.md`
- `<le/schematic.hpp>`: `le::schematic::Contents`, what the schematic view
  shows, `show_path`, `show_clock` and `show_fan`, which fill it, `collapse`,
  which makes it smaller (`CollapseOptions`: buses, registers, chains of
  buffers and, when asked for, whole trees of them), and `CellLogicLibrary`
  and `read_cell_logic`, which its symbols are drawn from
- the `le::tbb` CMake target (oneTBB, capped by `set_max_concurrency`)
- `le_add_extension()` (linking each `[dependencies]` extension's core
  library) and the `le_extension.toml` format
- `schema_ext.py`'s `VERSION`/`extend()` contract and the `codegen.schema`
  `Klass`/`Field` it uses
- the database classes (`le::Root`, the `<Type>Data` structs,
  `<Type>Changes` and `<Type>Id` handles, generated from `schema.py`)
- the core's C++ API, `views.hpp` (included by `<le/extension.hpp>`):
  `le::ReadView` (with `le::FlatConnectivity`), `WriteView`, `Transaction`, `Units`, `PointUm`, `RectUm`,
  `ShapeBuilder`, `Session`, `Renderer` and `RenderedFrame`; the SDK's
  `le::ext::` names for the first seven are the same classes
- the shape operations' types: `le::shape_ops::LayerOrPurpose`,
  `le::shape_ops::ShapeParent`, `le::BooleanOp`, `le::FractureDirection`
- the session state types: `le::SelectedObject`, `le::ShapePiece`,
  `le::SelectableObject`, `le::SchematicObject`, `le::SchematicLayer`, `le::PlacementSnap`, `le::Ruler`, `le::ViewState`, `le::ViewFlip`,
  `le::LefLayerWriteMode`
- the Tcl helpers `register_command_help` (with its optional attributes
  dict), `help` and `man`
- the `extensions.json` format and `le_shell`'s `-extensions`/`LE_EXTENSIONS_PATH`

The database classes follow Layout Engine's schema, which changes between
versions; renamed or removed fields there show up as compile errors.

**Versioning.** `LE_EXTENSION_API_VERSION` goes up by one whenever any of
the above changes in a way that can break a correct extension. Each bump is
listed below with what to change. Additions that can't break anything, such
as new functions or new optional manifest keys, don't bump it.

## Changelog

### API 1: Layout Engine 0.3

The first version.
- `le_extension.toml` with `[extension]`, `[compatibility]`,
  `[dependencies]` and `[contents]` (`cmake`, `tcl_procs`, `tcl_tests`,
  `resources`, `schema`, `migrations`).
- `le_add_extension()` with `CORE_SOURCES`, `CORE_INCLUDE`, `TESTS`,
  `TCL_SWIG`, `TCL_SOURCES`, `TCL_INIT`, `GUI_SOURCES` and `LINK`; its
  targets compile with `-Werror=return-type`.
- `le::ext::Registry`, `register_all()`, `ExtensionContext` (`read`,
  `write`, `transaction`, `data`), `ReadView::valid()`, `tcl_session()`,
  `init_tcl()`.
- `current_layout()`, `current_schematic()`, `current_abstract()` and
  `current_technology()` on `ExtensionContext`, `ReadView` and `WriteView`.
- Editing: `ExtensionContext::write(label)`, `WriteView::fail()`, and
  `create_<type>`/`update_<type>`/`delete_<type>` on `WriteView` with
  `<Type>Changes`, recorded for undo. `WriteView::root()` is read-only;
  `WriteView::unrecorded_root()` is the writable `Root` that bypasses them.
- Shape operations, on Shapes and Wires (`le::GeometryId`): `shape_bbox`
  on `ReadView` and `WriteView`;
  `shape_copy`, `shape_boolean`, `shape_to_polygons`, `shape_to_rects`,
  `shape_size`, `shape_outline_paths`, `shape_change_layer` and
  `remove_shape_piece` on `WriteView`.
- Wires from Shapes: `le::shape_to_wire`, `le::wire_to_shape`, and
  `set_wire_shape` on `WriteView`.
- Microns: `units()` on `ReadView` and `WriteView` (`Units`, `PointUm`,
  `RectUm`), and `WriteView::build_shape` (`ShapeBuilder`).
- GUI: `le::Icon` and `le::ext::icon` (the built-in icon set), `GuiRegistry` (`add_window`, `add_menu_item`, `add_toolbar_button`,
  `add_key_binding`, `add_settings_panel`, `add_font`),
  `GuiWindow`, `Dock`, `GuiMenuItem`, `GuiToolbarButton`, `ToolbarModes`,
  `GuiKeyBinding`, `ExtGuiContext` (with `font`), `register_all_gui()`.
- Overlays: `Registry::add_overlay`, `OverlayContext`, `request_redraw()`.
- A net's non-default rule and shield nets: `Net.non_default_rule`,
  `Net.shield_nets`, `le::routing_rule` and `le::routing_shield_nets`.
- Wire widths that follow the rule: `le::wire_width`, `le::wire_default_width`,
  `le::default_routing_width`, `is_taper` and `taper_rule` on `Wire` and
  `Shape`, and `Net.routes`.
- `with_data<T>()` on `ExtensionContext`, `OverlayContext` and
  `ExtGuiContext` (added in 0.3, without a version bump: it can't break an
  extension).
- Mutation listeners: `Registry::add_mutation_listener`, `MutationEvent`
  (added in 0.3, without a version bump: it can't break an extension).
  A listener's edits join the undo step of the change it was told about,
  and `MutationEvent::replay` marks an undo, a redo or a rollback (changed in 0.3,
  without a version bump).
- Session state on the views (added in 0.3, without a version bump: it
  can't break an extension): the selection (`selection`,
  `selection_version`, `select`, `select_entry`, `deselect`,
  `clear_selection`), the design view (`view`, `open_abstract`,
  `open_layout`, `fit_view`, `fit_rect`, `zoom`, `pan`, `set_view_flip`),
  rulers (`rulers`, `add_ruler`, `finish_ruler`, `clear_rulers`) and files
  (`read_lef`, `read_def`, `read_verilog`, `read_db`, `write_lef`,
  `write_def`, `write_db`, `write_verilog_stubs`), and
  `read_def_placements` with `DefPlacementsReport`. A `WriteView` no longer
  bumps the mutation version when it ends unless `unrecorded_root()` was
  used.
- Settings: `Registry::add_settings`, `SettingsSection`; `ExtensionInfo::directory`
  and `Registry::resource`.
- Rendering: `Render(purpose=Purpose(...), tiled=..., per_layer=..., label_field=..., outline_color=..., fill_color=..., fill_pattern=...)` on a class.
- Selecting rendered objects whole (added in 0.3, without a version bump):
  `le::RenderedObject` in `SelectedObject` and `SelectableObject`,
  `le::object_id` and `le::rendered_object`; a click on such an object's
  shape selects the object, no longer one of its shape's pieces. Edit
  mode's Move moves every shape of a selected object, and Delete
  (`delete_selected_pieces`) deletes the object.
- Database classes: `schema_ext.py` (`VERSION`, `extend(schema)`), its
  `schema_history/` and `migrations/` (`Migration(extension=...,
  depends_on_core=...)`, `--migrate-extension`), and the `"extensions"`
  entry in `.led` files. Every create field needs an `example`, from
  which `<name>_generated_tests` is built.
- `extensions.json` format 1.
- Rollback on failure (changed in 0.3, without a version bump):
  `WriteView::fail()` and `Transaction::fail()` roll back the edits they
  cover instead of keeping them as an undo step, to their own savepoint
  when nested in an open step. `WriteView::end_command(false)` rolls back
  the step. `WriteView::begin_command_scope`/`end_command_scope`
  (`le::editing::StepScope`) give one command a savepoint. Each command
  registered with `register_command_help` is rolled back when it raises an
  error.
- The views, `Transaction`, `Units`, `PointUm`, `RectUm` and
  `ShapeBuilder` are the core's C++ API (`views.hpp`, namespace `le`), with
  `le::Session` (owns a session) and `le::Renderer`; `le::ext::` names them
  too (changed in 0.3, without a version bump: the `le::ext::` names still
  work).
- The design view's interaction on the views (added in 0.3, without a
  version bump): `mode`/`set_mode`, `key_down`/`key_up`/`key_held`,
  `mouse_down`/`mouse_up`/`zoom_drag_down`/`cancel_drag`,
  `set_mouse_position`, Move (`arm_move`, `cancel_move`, snap modes),
  Resize (`arm_resize`, `resize_hover_axis`, shape snap modes),
  `delete_selected_pieces` and `apply_placement_orientation_op`, with
  `interaction_types.hpp`'s `InteractionMode`, `Key`, `PlacementSnapMode`,
  `ShapeSnapMode`, `OrientationOp`, `OrientationOpError` and `ResizeAxis`.
- Mode cursors (added in 0.3, without a version bump): `GuiMode::cursor`,
  `ExtGuiContext::set_cursor`/`reset_cursor`.
- `ReadView::snap_placement` and `PlacementSnap` (added in 0.3, without a
  version bump): where core Move would land a Placement.
- The Layers panel, view options and settings on the views (added in 0.3,
  without a version bump): `layer_rows` (`LayerRow`), `purposes`,
  layer/purpose visibility and selectability, the value filters
  (`ObjectFilter`), `set_viewport_size`, `display_point`, hierarchy depth,
  grid spacing, label and ruler label sizes, layer colors, theme,
  concurrency, flightline fanout, confirm-overwrite, undo limit,
  `save_settings`/`load_settings`/`has_unsaved_settings` and
  `le::default_settings_path()`.
- Undo and the database file on the views (added in 0.3, without a
  version bump): `undo`/`redo`/`can_undo`/`can_redo`, the command history
  (`command_history_size`/`_at`), `has_unsaved_database`, `db_path`,
  `database_is_empty`; `le::db_info`, `le::migrate_db` and
  `le::SessionRequests` (`Session::requests()`).
- Reading by class on `ReadView` (added in 0.3, without a version bump):
  `get_<type>(<Type>Query)` for every class, your own included (`of_`
  parents, a name glob and a `-filter`, under the shared lock; a bad
  filter is an error), `properties` and `parent` of an
  `le::ObjectId` (any class's id), and `le::object_kind_name`.
- Netlist edits and paths on the views (added in 0.3, without a version
  bump): `ReadView::property(id, path)` (a dotted property path such as
  `.net.name`) and `get_instances_by_path`/`get_nets_by_path`/
  `get_ports_by_path` (hierarchical paths, `**` for any depth);
  `WriteView::delete_net_cascade`, `rename_net` and `rename_instance`
  (keeping the linked Layout objects in step, as one undo step or part of
  the open one), `link_unresolved_instances`, and `begin_command`/
  `end_command` for a step that spans several views.
- `WriteView::delete_<type>_batch` (added in 0.3, without a version bump):
  deletes several objects of a class as one all-or-nothing edit.
- `ExtGuiContext::selected_object(index)` returns `std::optional<le::ObjectId>`
  (a piece as its Shape or Wire), not `LeObjectRef` (changed in 0.3,
  before it shipped); `le::object_kind_is_named` says whether Tcl's friendly
  ids name a class by its name.
- No C API (removed in 0.3, before it shipped): `api.hpp`, the `le_*`
  functions, `ExtensionContext::handle()` and `le::ext::to_c`/`from_c` are
  gone. Use the views; make a session with `le::Session` and give
  `session.handle()` to `ExtensionContext`.
- Report tables on `WriteView` (added in 0.3, without a version bump):
  `create_report_table`, `replace_report_table`, `delete_report_tables`
  and `write_report_csv`, with `ReportTableData`, `ReportColumn`,
  `ReportColumnType` and `ReportRow`; and `Klass(persistent=False)` for
  session-only database classes.
- Tcl help: an extension's commands are tagged as its own
  (`register_command_help`'s optional attributes dict), so Layout Engine's
  command reference leaves them out.
- Unique-per-parent names on extension classes (added in 0.3, without a
  version bump: it can't break an extension): `index=True,
  unique_per_parent=True` builds, with a name-based Tcl id under a
  `Layout`, `Abstract` or `Schematic`.
- Lists of plain values (changed in 0.3, before it shipped): a `str`,
  enum, number or `bool` field with `is_list=True` gets a
  `create_<type>`/`update_<type>` flag taking a Tcl list (update replaces
  the whole list, `{}` clears it, as it now does for a list of structs
  such as `-rects`) and a `<Type>Changes` member, so it now needs an
  `example` (one element); `get_properties` returns it as a Tcl list under
  its own name instead of `<name>_count`.
- Reference tokens in property tables (changed in 0.3, without a version
  bump): `properties(id)`, `get_properties` and the Property Viewer show a
  reference as the token `get_<type>s` returns for that object (numeric
  for a class without a unique name, a Net by its path from the current
  Schematic, `design:LIB/NAME` for an ambiguous Design), so it resolves.
- Extension modes and icons (added in 0.3, without a version bump: it
  can't break an extension): `Registry::add_mode` (`ModeInfo`),
  `GuiRegistry::add_mode` (`GuiMode`, `ModeEvent`), `InteractionMode::EXTENSION`
  with `extension_mode()` and `WriteView::set_extension_mode` on the views,
  `GuiToolbarButton::mode`, `GuiKeyBinding::mode`,
  `TOOLBAR_EXTENSION_MODES` (in `TOOLBAR_ALL_MODES`), `ReadView::pixel_to_dbu`,
  `le_add_extension(GUI_ICONS)` and `<le/extension_icon.hpp>`'s `IconSet`
  and `IconRef`, which `GuiToolbarButton::icon` and `le::ext::icon` now
  take (a `le::Icon` converts to one).
- Computed properties (added in 0.3, without a version bump: it can't
  break an extension): `Registry::add_property<IdT>(PropertyInfo, getter)`,
  `ComputedValue`, and `ExtensionInfo::prefix`. A getter may take an
  `ExtensionContext &` first, to read its extension's state, and then a
  `const Occurrence &` last, for a value per occurrence.
- Physical quantity field types and user units (added in 0.3, without a
  version bump: it can't break an extension): field types `time`,
  `capacitance`, `resistance`, `voltage`, `current`, `power`, `frequency`;
  `UserUnits`, `ReadView::user_units`, `WriteView::user_units`/
  `set_user_units`, `PropertyValue::Unit::TIME`... and `<user_units.hpp>`.
- Shared numeric arrays (added in 0.3, without a version bump: it can't
  break an extension): `Field(shared_array=True)` and `le::SharedArray<T>`;
  `report_properties` shortens lists of more than ten numbers.
- Parasitics (added in 0.3, without a version bump: it can't break an
  extension): the core `RcCorner` and `NetParasitics` classes,
  `<le/parasitics.hpp>`'s `ParasiticsBuilder` and
  `le::edit::check_net_parasitics` (`docs/PARASITICS.md`). A coupling
  capacitance may have no other net (`NetParasitics.cc_other` unset;
  `add_coupling(node, farads)`): skip an id that isn't `valid()`.
- SPEF (added in 0.3, without a version bump: it can't break an
  extension): `WriteView::read_spef` and `write_spef`, with
  `SpefReadOptions` and `SpefReport`; Tcl `read_spef` and `write_spef`.
  `NetParasitics` has new fields, `part_*`, for a net whose RC comes from
  several blocks' files.
- Occurrence references and reference lists (added in 0.3, without a
  version bump: it can't break an extension): `Field(occurrence=True)`,
  `is_list=True` on a reference field, `<Type>Query::of_<field>` for
  each; saved in `.led` files; `unset_elements=True` for a list with unset
  elements. A property path or `-filter` past one
  names what it reaches in the occurrence it stores, and `full_name` can
  end a path of hops.
- Inverse lists (added in 0.3, without a version bump: it can't break an
  extension): `Field(inverse=...)` on a plain reference, read with
  `Root::get_<class>_<name>`; core's `Net.pins`, `Net.ports`,
  `Instance.placements` and `Design.instances`.
- Lists of physical quantities (added in 0.3, without a version bump: it
  can't break an extension): `is_list=True` (and `shared_array=True`) on
  `time`, `capacitance` and the other quantity types, in user units in
  Tcl; `PropertyValue::make_string`'s `unit`, which tags a list of SI
  numbers.
- Object tokens (added in 0.3, without a version bump: it can't break an
  extension): `resolve_token(token)` and `resolve_token<IdT>(token)` on
  `ReadView` and `WriteView` resolve a Tcl object token as the core
  commands do.
- Occurrences (added in 0.3, without a version bump: it can't break an
  extension): `le::Occurrence`, `le::OccurrenceOf<IdT>`,
  `resolve_occurrence_token` and `format_token` on both views,
  `properties`/`property` taking an occurrence, and
  `get_instance_occurrences_by_path`/`get_net_occurrences_by_path`/
  `get_port_occurrences_by_path`, `<Type>Query::occurrence`; a netlist
  object's `full_name` property, usable in `-filter`. Tcl tokens below the current Schematic keep the path they
  were reached by, path searches return one token per placement, and a
  Pin's token is `pin:INSTANCE/NAME` (its name is unique within its
  Instance) instead of numeric.
- Netlists (added in 0.3, without a version bump: it can't break an
  extension that sets fields by name): `WriteView::write_verilog`,
  `Net.constant` (the `le::LogicValue` a net is tied to),
  `Instance.parameters` (`NAME=value` each) and `Schematic.left_out` (what
  the read didn't keep). `read_verilog` makes a `NetBus` for a module's
  internal vectors too, not only for its ports.
- Marks for optimization (added in 0.3, without a version bump, as above):
  `Instance.dont_touch` and `Instance.size_only`. Layout Engine's own edits
  don't refuse a marked instance: an extension that optimizes must leave a
  `dont_touch` one, and everything inside it, as it is, and may only exchange
  a `size_only` one for another size of the same cell.
- Clearing an optional reference (changed in 0.3, without a version bump):
  `update_<type>` given an invalid id for an optional reference clears it
  instead of refusing it; Tcl's `update_<type> -<field> {}` does the same
  (it used to leave the field unchanged). A required reference given an
  invalid id is still refused.
- oneTBB for extensions (added in 0.3, without a version bump: it can't
  break an extension): `LINK le::tbb` in both a source build and the
  prebuilt SDK, which now ships oneTBB's headers; its parallelism is capped
  by `set_max_concurrency`.
- Another extension's state (added in 0.3, without a version bump: it
  can't break an extension): `ExtensionContext::other(name)` and
  `ExtGuiContext::other(name)` return a context on the same session for
  another extension built into the process.
- A dependency's C++ (added in 0.3, without a version bump: it can't break
  an extension): `le_add_extension()` links each `[dependencies]`
  extension's core library and its `CORE_INCLUDE` directories.
- Parent-scoped names (added in 0.3, without a version bump: it can't break
  an extension): a `unique_per_parent` name under a named parent other than
  `Layout`/`Abstract`/`Schematic` gets a `type:PARENT/NAME` Tcl id instead
  of a numeric one (numeric tokens still resolve), and an extension class
  may set `has_current_access=True`.
- Session-managed classes and edit control (added in 0.3, without a
  version bump: it can't break an extension): `Klass(undoable=False)`,
  `tcl_create`/`tcl_update`/`tcl_delete`, `Field(read_only=True)`,
  `Registry::add_create_check`/`add_update_check`/`add_delete_check`,
  `WriteView::create_<type>_batch` and `ChangeOp::BULK` in
  `MutationEvent::changes`.
- Property paths through lists (changed in 0.3, without a version bump):
  `property(id, path)` and `get_properties` read a field after hops off
  every object the hops reach (`.arcs.tables.kind`), one value per object
  as a Tcl list, and a list field after hops too (`.hello_tables.values`);
  doubles show the shortest text that reads back exactly
  (`format_property_text`) instead of six decimals.
- Field defaults (changed in 0.3, without a version bump): a field's
  `default` initializes its `<Type>Data` member and is what
  `create_<type>` gives an omitted flag, which is now optional (it used
  to be required for a number, or 0, `""` or false otherwise). An omitted
  `is_optional` bool is created unset instead of false. A `dbu` field
  can't have a default.
- Unset optional fields (changed in 0.3, without a version bump): an
  unset `is_optional` field's `PropertyValue` is the new
  `PropertyValue::Type::NONE` (`make_none`, `has_value()`) instead of its
  type's zero (or an empty string for an enum). It shows as `{}` in
  `get_properties` and blank in the Properties panel, and in `-filter`
  equals only `{}` (`.load == {}`), so `!=` a value matches it and `<`/`>`
  never do; a bool field accepts `== {}`. Code switching on
  `PropertyValue::type` needs a `NONE` case.
- Clearing optional fields (changed in 0.3, without a version bump):
  `update_<type> -<field> {}` unsets a single `is_optional` field instead
  of leaving it unchanged, and `<Type>Changes` has a `clear_<field>` per
  such field. `Root::update_<type>` takes the same flags as trailing
  parameters, defaulting to false.
- Root-level current objects (changed in 0.3, without a version bump):
  `get_<type>s` without `-of` on a root-level class with
  `has_current_access=True` (Technology, or an extension's class with no
  parent) lists every object instead of only the current one (or none);
  the current object still scopes its children's gets and short tokens.
- `-of` with an unknown token (changed after 0.3.1, without a version bump):
  every `get_<type>s -of` fails when a token names no object instead of
  searching its default scope, as the generated `get_<type>s_cmd` does for
  a nonempty `of_` token.
- `-of` with an empty list (changed after 0.3.1, without a version bump):
  `get_<type>s -of {}` is an error instead of a search of the default
  scope, so `get_pins -of [get_instances nope]` fails. Check a list that
  may be empty before passing it, or leave `-of` out for the default scope.
- Global routes (added after 0.3.1, without a version bump: it can't break
  an extension): the core `GlobalRoute` class, which global routers write and
  RC estimators read, `<le/global_route.hpp>`'s `GlobalRouteBuilder` and
  `le::edit::check_global_route` (`docs/GLOBAL_ROUTES.md`).
- Liberty files (added after 0.3.1, without a version bump: it can't break
  an extension): `<le/liberty.hpp>`'s streaming parser and its reader of
  Boolean functions. The prebuilt SDK now needs zlib's development files.
- Liberty libraries (added after 0.3.1, without a version bump): the core
  `Liberty...` classes, `liberty_libraries()` on the views, `<le/liberty.hpp>`'s
  `build_files`, `load_libraries` and `CompiledLibraries`, and Tcl
  `read_liberty` and `liberty_report` (`docs/LIBERTY.md`). They replace the
  `liberty` extension, which a build now refuses: remove it from
  `le_project.toml` and from your `[dependencies]`, include `<le/liberty.hpp>`
  instead of its headers, write `le::liberty::` for `liberty::`,
  `view.liberty_libraries()` (or `ctx.liberty_libraries()`) for
  `liberty::libraries(ctx, root)`, `LE_LIBERTY_TEST_DATA_DIR` for
  `liberty::test_data` in tests, and
  `read_liberty` for `liberty_read`.
- The schematic view (added after 0.3.1, without a version bump: it can't
  break an extension): `ReadView::schematic_contents()`,
  `WriteView::set_schematic_contents()`, and `<le/schematic.hpp>`'s
  `le::schematic::show_path` and `show_clock`, which fill it. Its window:
  `WriteView::open_schematic()`, the `schematic_layer_*` members,
  `cell_logic()` and `set_cell_logic()` for its symbols, and
  `le::SchematicObject` in `SelectedObject` and `SelectableObject`, so a
  selection can hold netlist objects. A `std::visit` of an entry needs a case
  for it.
- `OverlayContext::current_layout()` (added after 0.3.1, without a version
  bump): the Layout on show, so an overlay draws only over its own.
- Bools as `true` and `false` (changed after 0.3.1, without a version bump):
  `get_properties`, `report_properties`, the Properties panel and every
  command returning a bool (`undo`, `redo`, `get_layer_visible`, an
  extension's own SWIG function) give `true`/`false` instead of `1`/`0`.
  Every flag, setter and `-filter` still takes `1` and `0`, and a list of
  bools now also takes `true` and `false`. In a script, `if {$x}`, `!$x`
  and `$x && $y` work as before, but a comparison with a number
  (`$x == 1`, `$x != 0`) is now wrong without an error, and arithmetic (`$x + 1`, `incr`) fails:
  write `$x == true`, or `[expr {bool($x)}]` for a 1 or 0. In C++, a bool's
  `PropertyValue` is the new `PropertyValue::Type::BOOL` (`make_bool`),
  still with its 1 or 0 in `int_value`, so a `switch` on the type needs a
  `BOOL` case, and `ComputedValue` holds a `bool` too.
