---
paths:
  - ".github/**"
  - "Dockerfile.*"
  - "docker-compose.yml"
  - "cmake/bundle_*"
  - "scripts/ci_docker_run.sh"
  - "src/tcl/le_shell_launcher.sh"
  - "docs/RELEASING.md"
---

# CI, releases and bundles

- GitHub CI (`ci.yml`) runs `Dockerfile.linux-ci` through
  `scripts/ci_docker_run.sh` (a cached ccache, 3 jobs) in two tiers: every PR
  gets the GCC Debug build and tests (and `le-integration` when a change can
  affect `le`); Clang, the Release build and `le-toolchain` run nightly, on
  demand, on a PR labelled `full-ci`, and from `release.yml` before a tag is
  released. The nightly `coverage` job reports with no minimum
  (`scripts/coverage_summary.py` writes its table).
- Releases come from `Dockerfile.linux-release`, which packages the `bundle`
  install component: a flat, relocatable directory whose own files win over a
  build tree's (`find_resource` looks beside the executable first). Its
  `le_shell` is a launcher (`src/tcl/le_shell_launcher.sh`) for
  `le_shell.bin`, taking each library in `runtime/<soname>/`
  (`cmake/bundle_runtime.cmake`) only when the host lacks it or has an older
  C++ runtime.
- Releases are signed `vX.Y.Z` tags matching `project(... VERSION)`;
  `docs/RELEASING.md` covers the release key and the steps.
