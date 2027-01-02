# Building from source

**Just want to run it?** Signed, portable Linux x86_64 releases (glibc 2.28+)
are on the [GitHub Releases](../../../releases) page; see
`docs/RELEASING.md` to verify one. They need no build tools.

A source build needs a C++23 compiler, CMake, the libraries Layout Engine
links and Python with codegen's packages. There are three ways to get them:

- **An `le` project:** `le toolchain` provides all of it, without root
  (`tools/le/README.md`). This is the way to build extensions.
- **Without `le`, on any x86_64 Linux, without root:** the same toolchain,
  from conda-forge via pixi (below). The machine needs only CA certificates,
  git and tar.
- **The machine's own packages:** `tools/le/bin/le doctor --source` lists
  what's missing and the apt or dnf package for each (see "With the
  machine's own packages").

Docker users can also run `docker compose run --rm ci` (`Dockerfile.linux-ci`).

## 1. Get the toolchain (once)

[pixi](https://pixi.sh) is a single static binary. Use the version `le`
pins (`PIXI_VERSION` and `PIXI_SHA256` in `tools/le/le/toolchain.py`):

```
curl -fsSL -o pixi.tar.gz https://github.com/prefix-dev/pixi/releases/download/v0.81.0/pixi-x86_64-unknown-linux-musl.tar.gz
echo "7aa3ec39aecceff9062fa2ed4d42cbaa0bdc25ddea727d048e061cf188d434f6  pixi.tar.gz" | sha256sum -c -
tar xzf pixi.tar.gz && mkdir -p ~/.local/bin && mv pixi ~/.local/bin/
cd toolchain && pixi install --frozen
```

`toolchain/pixi.toml` lists the toolchain (GCC 14, CMake, make, bison,
SWIG, Boost, oneTBB, Tcl, X11, Mesa, ccache, Python with jinja2
and click, ...); `toolchain/pixi.lock` pins every package. The environment
(about 1.7 GB) goes in `toolchain/.pixi/`.

## 2. Configure, build and test

Inside the environment (`pixi shell` in `toolchain/`, then back to the
repository root), point CMake at the environment's own compilers and
libraries. The target-prefixed compiler names matter: CMake then also finds
the environment's `ar`/`ranlib`/`objdump` instead of the host's.

```
TC=$CONDA_PREFIX
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_C_COMPILER=$TC/bin/x86_64-conda-linux-gnu-gcc \
    -DCMAKE_CXX_COMPILER=$TC/bin/x86_64-conda-linux-gnu-g++ \
    -DCMAKE_PREFIX_PATH=$TC -DCMAKE_FIND_ROOT_PATH=$TC \
    -DCMAKE_FIND_ROOT_PATH_MODE_LIBRARY=ONLY -DCMAKE_FIND_ROOT_PATH_MODE_INCLUDE=ONLY \
    -DCMAKE_FIND_ROOT_PATH_MODE_PACKAGE=ONLY -DPython3_EXECUTABLE=$TC/bin/python3
cmake --build build -j4
ctest --test-dir build --output-on-failure
```

For a Release tree (what benchmarks and the shipped `le_shell` use), the
same with `-B build_release -DCMAKE_BUILD_TYPE=Release`. A Profile tree
(`-DCMAKE_BUILD_TYPE=Profile`: Release plus debug info) turns on Tracy
instrumentation; any tree can set `-DLE_ENABLE_TRACY=ON` or `OFF`.

## Stale saved values

Some values are saved between reads: an object's property table in Tcl, the
Instance path to each Schematic, a Design's connectivity. In a Debug build
with `LE_CHECK_SAVED_VALUES=1`, every read of one also computes it afresh and
aborts, naming it, if the two differ. `ctest` sets it for every test, an
extension's included (`LE_CHECK_SAVED_VALUES=0 ctest ...` leaves it off);
anything else, such as a script run by `le_shell`, needs it set. Expect large
designs to be slow with it on. A Release build has none of it.

`random_edits_tests` makes random sequences of edits, undo, extension state
changes, and save and reload with the checks on. A failure prints its seed
and steps; to run a seed again, or many new ones:

```
LE_RANDOM_SEED=7 build/random_edits_tests
LE_RANDOM_SEED=1000 LE_RANDOM_SEEDS=500 LE_RANDOM_STEPS=400 build/random_edits_tests
```

## Sanitizer trees

`-DLE_SANITIZER=thread`, `address` or `undefined` builds a tree with that
sanitizer, every dependency the build compiles included:

```
cmake -S . -B build_tsan -DCMAKE_BUILD_TYPE=Debug -DLE_SANITIZER=thread
cmake --build build_tsan -j4
ctest --test-dir build_tsan --output-on-failure
```

A `thread` tree builds oneTBB from source with TSan instead of using the
machine's: TSan can't see the synchronization inside an uninstrumented
`libtbb`, and reports every hand-off through the render pipeline's flow graph
as a race. Nothing else is needed; a report from such a tree is worth
looking at. The vendored LEF/DEF parsers (built by their own Makefiles)
aren't instrumented.

## Coverage

A Clang (19+) tree with `-DENABLE_COVERAGE=ON` instruments every Layout Engine
target (libraries, `le_shell`, `le_tcl.so`, the tests and the example
extensions) and builds them at `-O0`:

```
cmake -S . -B build_cov -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DENABLE_COVERAGE=ON
cmake --build build_cov --target coverage -j4
```

`coverage` runs the whole ctest suite and writes a line and branch report
over every instrumented binary, generated code included, to
`build_cov/coverage/report.txt` (and `lcov.info`). It needs `llvm-profdata`
and `llvm-cov` of the compiler's LLVM version; pass `-DLLVM_PROFDATA_EXE=`
and `-DLLVM_COV_EXE=` if they aren't on `PATH`. `coverage-python` runs
codegen's and `le`'s unit tests under coverage.py into
`build_cov/coverage/python/`; `-DLE_COVERAGE_PYTHON=` picks a Python that has
`coverage`, `jinja2` and `click`.

`python3 scripts/coverage_summary.py . build_cov` prints the C++ report as a
table per module, leaving out the tests themselves. CI's `coverage` job does
all of this nightly: the table is on the run's summary page and the reports
are its `coverage` artifact, kept 30 days. There is no minimum. The
runner has no display, so code that needs a real window (`src/gui/le_gui.cpp`) shows as not run. To run
it on a branch: `gh workflow run ci.yml --ref <branch> -f full=false -f coverage=true`.

## With the machine's own packages

`le doctor --source` checks each item: a C++23 compiler (GCC 13+ or
Clang 19+), CMake 3.25+, make, bison, SWIG 4+, Python 3.11-3.13 and the
Boost, zlib, oneTBB, Tcl 8.6, X11 and OpenGL development
packages. Install codegen's packages for the Python CMake will use, then
configure as usual:

```
python3 -m pip install ./codegen
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DPython3_EXECUTABLE=$(command -v python3)
```

## Run it

```
./build/le_shell
```

finds `le_tcl.so` and the procs in its build tree. To make a
self-contained, relocatable copy (the same layout as a release), install
the `bundle` component:

```
cmake --install build_release --component bundle --prefix ~/le_bundle
~/le_bundle/le_shell
```

The bundle's own files always win over the build tree's, so it can be
copied to another machine as-is. It carries the shared libraries a machine
may lack or have too old (libstdc++, libgcc_s, Tcl and its packages, zlib, and
libglvnd's GL dispatch and the X11 client libraries) in `runtime/`; its
`le_shell` is a small launcher that uses each only when the machine doesn't
provide it, or provides an older C++ runtime, then starts `le_shell.bin`.
`LE_BUNDLED_LIBRARIES=all` (or `none`) overrides the choice. The machine
needs a glibc at least as new as the one the bundle was built against (2.28
with the toolchain above), and, for the GUI, its own GL driver (Mesa, or a
GPU vendor's). To build extensions in, see `docs/EXTENSION_SDK.md`.

`licenses/` holds the license of every third-party component in the
bundle: each fetched dependency's from its source, and each library in
`runtime/` (and any dependency found on the system) from the rpm or dpkg
package that installed it. A library no package owns (a conda toolchain's,
say) is reported with a warning; `-DLE_BUNDLE_LICENSES_REQUIRED=ON`, which
the release build sets, makes that an error.

## After a source change

Rebuild and test with step 2's `cmake --build`/`ctest` lines; CMake
reconfigures itself when `CMakeLists.txt` changes. Editing
`src/database/schema.py` needs nothing extra: the build regenerates the code
(the `regen-database` skill covers the version bump, snapshot and golden
files a schema change needs).

The vendored LEF/DEF parsers build in-source (`src/lefdef/{lef,def}/`) and
trust timestamps, so objects from another toolchain (a different compiler,
a container) break the build with confusing errors. Delete them, and the
build tree, the way `Dockerfile.linux-ci`'s CMD does:

```
find src/lefdef/lef src/lefdef/def \( -name '*.o' -o -name '*.a' -o -name 'lef.tab.*' -o -name 'def.tab.*' -o -name '*.output' \) -delete
rm -rf src/lefdef/{lef,def}/{lib,include,bin}
```
