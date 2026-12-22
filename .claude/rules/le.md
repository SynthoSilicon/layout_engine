---
paths:
  - "tools/le/**"
  - "toolchain/**"
---

# `le`, the package manager

Stdlib-only Python 3.11+ (`tools/le/bin/le`); usage in `tools/le/README.md`.
Unit tests run under ctest, the end-to-end build with
`-DLE_TEST_PACKAGE_MANAGER=ON`.

- A project is `le_project.toml`/`le_project.lock`, with GitHub (SSH-signed
  tags/commits checked against `[trust]`; tag or `version` range) and path
  sources.
- How a project builds: script-only ones run a signed release bundle
  (`releases.py`, cached); a release's compiled extensions without a schema
  build against its signed prebuilt SDK (`.le/sdk`, `build.build_with_sdk`),
  falling back to source without one; others build from source into `.le/` as
  a generated `add_subdirectory` superbuild, with the host's compilers or,
  with `[build] toolchain = true` (`toolchain.py`), inside the conda-forge
  environment from `toolchain/`, made by a pinned pixi and shared per lock.
- Signatures are checked with `ssh-keygen -Y` (OpenSSH 8.1+): the host's, else
  conda-forge's, which `openssh.py` fetches the same way.
- Authoring (`authoring.py`): `new-extension` copies one of
  `examples/templates/`, renaming every identifier derived from the template's
  name and prefix, with a `LICENSE` only if `--license` names one
  (`licenses.py`); `test`, `makemigration`, and `check` (parses `db_info` from
  the project's `le_shell`).
- `agents.py` writes every extension's `AGENTS.md`/`CLAUDE.md` from
  `examples/templates/AGENTS.md.in`/`CLAUDE.md.in`; `le install` rewrites its
  marked SDK section in path extensions for the project's Layout Engine
  version, `le agents` on demand. It loads into every agent session on every
  extension, so keep it short.
- Reuses `codegen/codegen/extension_manifest.py`. `-DLE_BUILD_LE_BINARY=ON`
  freezes it with PyInstaller into the bundle (the release build does);
  `tools/le/build_wheel.py` makes its pip wheel, carrying that data in
  `le/_data` (`install.py`'s `_PACKAGED`).
