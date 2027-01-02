# le: the Layout Engine package manager

`le` builds a Layout Engine **project**: Layout Engine plus the extensions a
project lists, installed into the project's `.le/` directory.
Writing an extension: [docs/EXTENSION_SDK.md](../../docs/EXTENSION_SDK.md).

It needs git 2.34+ and `tar`. Signatures are checked with `ssh-keygen -Y`
(OpenSSH 8.1 or later); on a machine without one (stock Rocky 8 has 8.0)
`le` makes its own from conda-forge in its cache, without root, which
needs x86_64 Linux with CA certificates. Install it with pip (Python 3.11+,
standard library only) from a release's wheel:

```
pip install https://github.com/SynthoSilicon/layout_engine/releases/download/vX.Y.Z/layout_engine_le-X.Y.Z-py3-none-any.whl
```

Each release bundle also carries `le` as a single executable; from a
checkout, run `tools/le/bin/le`.

How Layout Engine itself is installed:

- **Release bundle**: when every extension is Tcl-only and Layout Engine
  comes from GitHub by tag or version range, `le` downloads that release's
  bundle and its signature, checks it against Layout Engine's release key,
  and runs its `le_shell`. No compiler or cmake needed.
- **Prebuilt SDK**: when the compiled extensions have no database classes
  (no `schema`), Layout Engine comes from GitHub by tag or version range
  and `[build] toolchain` is off, `le` downloads that release's SDK and
  its signature, checks it the same way, and compiles only the extensions,
  relinking `le_shell` and `le_tcl.so` (`build.build_with_sdk`). Needs
  cmake, SWIG and Tcl development files and the SDK's compiler
  (GCC 13; `g++-13` is used if the default `c++` is another version). A
  release without an SDK falls back to a source build.
- **Built from source**: otherwise (an extension schema, a `rev` pin, a
  local `path`, le's toolchain), it builds Layout Engine with the extensions, which needs
  everything a source build needs (`docs/BUILD.md`), or `le toolchain`,
  which provides all of it without root. It generates a superbuild
  in `.le/superbuild/` that embeds Layout Engine with `add_subdirectory`.

## Quick start

```
le init my_chip                        # le_project.toml + .gitignore (.le/)
cd my_chip
le trust acme @acme_release_key.pub    # whose signatures you accept
le add acme_router --github acme/acme_router --version ">=1.4, <2" --publisher acme
le add my_checks --path ../my_checks   # a local extension
le shell                               # builds if needed, then runs le_shell
```

## Commands

| Command | What it does |
|---|---|
| `le init [dir] [--name N] [--layout-engine-path P \| --layout-engine-rev R [--layout-engine-github OWNER/REPO]] [--license L [--copyright NAME]]` | Creates `le_project.toml`, asking for this `le`'s Layout Engine minor series (e.g. `">=0.4, <0.5"`), a local checkout with `--layout-engine-path`, or an unreleased commit or branch with `--layout-engine-rev` (see Signatures), in `SynthoSilicon/layout_engine` or the fork `--layout-engine-github` names. `--license` writes a `LICENSE` (below). |
| `le add <name> --github OWNER/REPO [--subdir DIR] (--tag T \| --rev R \| --version RANGE) --publisher P` | Adds a GitHub extension to `le_project.toml`. A range picks the highest matching signed `vX.Y.Z` tag. `--subdir` names the extension's directory when it isn't at the repository's root. `--allow-unsigned` accepts it unsigned (development only). |
| `le add <name> --path DIR` | Adds a local extension (never signed or locked), checking its manifest. |
| `le remove <name>` | Removes one, refusing if another extension depends on it. |
| `le trust <publisher> <key \| @file>` | Trusts an SSH public key to sign that publisher's releases. |
| `le install` | Installs exactly what the lock says, or resolves and writes the lock if `le_project.toml` changed. |
| `le update [name...]` | Resolves the named entries again (all if none), ignoring the lock, then installs. |
| `le list` | What's installed: versions, sources, commits, signers, release or source build. |
| `le shell [args...]` | Runs Layout Engine's `le_shell` with the project's extensions, reinstalling first if anything changed (including files in a `--path` extension). |
| `le bundle <dir>` | Copies the installed project (Layout Engine, its extensions with their `LICENSE` and `NOTICE` files, the startup script) into a new or empty directory: self-contained and relocatable, to deploy. |
| `le toolchain [--off]` | Builds the project with le's own toolchain from now on (`[build] toolchain = true`), then installs: GCC 14, cmake, every library a source build needs and Python with codegen's packages, from conda-forge without root (Layout Engine's `toolchain/pixi.toml`/`pixi.lock`), made once by a pinned, checksum-verified pixi and shared by every project on the same lock. The machine needs only git, tar, ssh-keygen, CA certificates and x86_64 Linux. `--off` goes back to the machine's own compilers. |
| `le doctor [--source]` | Checks this machine has what the project needs, one line per item: `ok`, `missing` (with the package to install for apt or dnf) or `optional`. A release-bundle project needs git, tar and ssh-keygen; a source build also a C++23 compiler (GCC 13+ or Clang 17+), cmake 3.25+, make, bison, SWIG 4+, Python 3.11-3.13 and the Boost, zlib, oneTBB, Tcl, X11 and OpenGL headers (ccache is optional). Outside a project, or with `--source`, it checks for a source build. Exits 1 if anything required is missing. `le install` runs the same checks before a project's first source build. |
| `le check <file.led>` | Whether a `.led` file loads in this project: for Layout Engine and each extension the file holds objects of, `matches`, `will migrate`, `missing` (with the `le add` line) or `too new`. Exits 1 if it can't load. |
| `le --version` | Prints `le <version>`: the Layout Engine version this `le` came with, whether it runs from a pip install, a release bundle or a source checkout. |

Writing extensions:

| Command | What it does |
|---|---|
| `le new-extension <name> [--template empty\|full\|command\|tcl] [--prefix P] [--description D] [--directory DIR] [--license L [--copyright NAME]]` | Creates an extension from a template, renamed throughout, at schema 0.1.0 with no history: `empty` (the default) is a compiled extension that does nothing yet, `full` has one of everything an extension can have with comments explaining each, `command` is Tcl commands in C++ with no database classes (so it builds on the prebuilt SDK), `tcl` is Tcl procs only. Each also gets `AGENTS.md` and `CLAUDE.md` (below), and with `--license` a `LICENSE`. Needs no project. |
| `le agents [DIR]` | Writes an extension's `AGENTS.md` and `CLAUDE.md` (default: the current directory), or brings `AGENTS.md`'s SDK guide up to this `le`'s Layout Engine version. Refuses an `AGENTS.md` without one intact guide section. |
| `le test [name...]` | Builds and runs the named extensions' tests (all if none) in the project build; on a release bundle, runs their `tcl_tests` through its `le_shell`. |
| `le makemigration <name> --name <slug> [--non-interactive]` | Drafts a path extension's next schema migration with codegen, against the project's Layout Engine source. Bump `VERSION` in `schema_ext.py` first; it doesn't rebuild, since the new version doesn't build until its migration exists. |

`--license` takes `apache-2.0` (which also writes a `NOTICE` with the
copyright line), `mit`, `bsd-3-clause` or `proprietary` (all rights
reserved); `--copyright` names the holder, by default git's `user.name`.
`le` never picks a license: without the option it writes none, and
`new-extension` says so. A `LICENSE` or `NOTICE` already in the project's
directory is never replaced. The template code a new extension starts from may
be used under any license, without attribution
(`examples/templates/README.md`).

`install` and `update` first print the Layout Engine they resolved: its
version, schema version and source (e.g. `le: layout_engine 0.4.0 (schema
0.52.0) from path:/work/layout_engine`). With a `path` source, they warn
when the project holds another Layout Engine checkout that the path passes
over: a `layout_engine/` directory, or a `.gitmodules` entry whose path or
URL is named `layout_engine`.

A tag must match the version in its `le_extension.toml`. `install` and
`update` refuse to move anything to a lower version than the lock has
unless given `--allow-downgrade`.

An extension's `AGENTS.md` holds instructions for AI coding agents, and its
`CLAUDE.md` points Claude Code at it. The SDK guide in `AGENTS.md`, between
`<!-- le:sdk X.Y.Z begin -->` and `<!-- le:sdk end -->`, is `le`'s: `install`
and `update` rewrite it in each `path` extension that has one, for the
project's Layout Engine version (when that Layout Engine ships the guide).
The rest of the file is the author's and never changes. A GitHub
extension's copy is left to its author.

`add` and `remove` only edit `le_project.toml`; `le shell`, `le test`,
`le check`, `le bundle` and `le install` build what changed first.
`add`, `remove` and `trust` keep the file's comments.

## Files

- `le_project.toml`: what you want. Commit it. Its `[build]` table sets
  `type` (default `Release`), `jobs` (default `$LE_BUILD_JOBS`, else every
  CPU), `toolchain` (`le toolchain`), and `cmake_args`: other CMake
  options for the source build, e.g. `["-DLE_ENABLE_TRACY=OFF"]`.
  `-DPython3_EXECUTABLE=...` there replaces codegen's Python environment
  (below) with your own interpreter, which must have codegen's packages.
- `le_project.lock`: what was installed, i.e. each GitHub source's tag,
  commit and signing key, and the release bundle's sha256. Commit it, so everyone builds the same thing. A
  locked install refuses a tag that now points elsewhere, or a different
  signing key; `le update` accepts the change.
- `.le/`: sources, the build tree and the bundle. Never commit it; it can be
  deleted and rebuilt.
- `~/.layout_engine/cache/` (or `$LE_CACHE_DIR`): git mirrors and unpacked
  release bundles shared by every project, and `sources/` (or `$LE_DEPS_DIR`):
  fetched dependencies' sources (slang, Blend2D, ...), one directory per
  dependency and declared URL or tag, downloaded once per machine. Only
  sources are shared: each project builds its dependencies in its own
  `.le/build`, so build types, compilers and `cmake_args` never collide.
  `python/` holds codegen's Python environments for source builds: a venv
  with codegen's packages (jinja2, click) per requirements and Python
  version, made from the newest Python 3.11-3.13 found (the one running
  `le`, from a checkout) and passed to CMake, so nothing needs
  `pip install ./codegen`. Without network access or Python's `venv`
  module, `le` uses that Python directly if it already has the packages;
  otherwise it says so and how to set `-DPython3_EXECUTABLE`.
  `toolchain/<key>/` holds `le toolchain`'s environments, one per
  toolchain lock (a project builds inside it with its target-prefixed
  compilers and only its libraries, and codegen uses its Python), and
  `pixi/<version>/` the pinned pixi that makes them, and `openssh/<key>/`
  the OpenSSH `le` checks signatures with when the machine's can't. Switching a project to
  or from the toolchain starts its `.le/build` afresh.

## Signatures

A GitHub extension's tag must be SSH-signed by a key you trusted for its
publisher (`le trust`). A `--rev` pin must point at a signed commit. Layout
Engine's own tags and release bundles are checked against its release key
(`assets/keys/allowed_signers`, built into the `le` executable). Publishers sign tags with `git tag -s` and
`gpg.format=ssh`; see `docs/RELEASING.md` for how Layout Engine does it.

Only Layout Engine's release tags carry its release key, so to build an
unreleased commit (to test before a release, or a branch or fork in
development) pin it with `allow_unsigned` - `le init --layout-engine-rev`
writes this:

```toml
[layout_engine]
github = "SynthoSilicon/layout_engine"   # or a fork
rev = "main"                         # a commit, or a branch
allow_unsigned = true
```

The lock records the commit a branch resolved to; `le update layout_engine`
moves it to the branch's latest commit.

## Tests

`python3 -m unittest discover -s tests -t .` from `tools/le` (ctest
`le_package_manager_unit`), using fake GitHub repos and a stubbed build.
`tests/integration_test.py <source dir>` builds a real project, then runs a
script-only project on a signed bundle of that build (ctest
`le_package_manager_integration`, with `-DLE_TEST_PACKAGE_MANAGER=ON`). CI
runs it in its own job (`le-integration`) when a change touches what `le`
depends on, and in the full tier (nightly, on demand, on a PR labelled
`full-ci`, before a release) also on stock Rocky Linux 8 with `le
toolchain` (`le-toolchain`).

The `le` executable is built with `-DLE_BUILD_LE_BINARY=ON` (needs
PyInstaller for CMake's Python), which installs it into the bundle; the
release build does this. The wheel comes from `tools/le/build_wheel.py
<source dir> <version> <out dir>` (stdlib only; the release workflow runs
it): it carries `le`, codegen's `extension_manifest.py` as `le._codegen`,
and in `le/_data` the release key, `examples/templates/` and the version,
where `le` looks when it runs from an installed package. Tested by
`tests/test_wheel.py`, which installs it into a fresh venv.
