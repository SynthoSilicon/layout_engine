---
name: build-test
description: Configure, build, and run tests for the backend C++ project. Use whenever the user asks to build, compile, or run tests for this repo.
user-invocable: true
allowed-tools:
  - Bash
  - Read
---

# Build and test the backend

1. **Configure and build:**

   ```
   cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
   cmake --build build -j4
   ```

   Keep `-j4`: a higher or unbounded `-j` runs out of memory (`cc1plus` gets
   killed).

2. **Run tests via ctest:**

   ```
   ctest --test-dir build --output-on-failure
   ```

3. **Don't rebuild `build_release/` (Release) as routine** - the user
   builds it when they need it for benchmarks or performance testing. Only
   build it when asked, or when running a benchmark:

   ```
   cmake -S . -B build_release -DCMAKE_BUILD_TYPE=Release
   cmake --build build_release --target api pipelines io le_shell le_tcl -j4
   ```

   `build_release/` is `.gitignore`d, same as `build/`.

6. **If `lef_lib` fails to build** with something like
   `ranlib: liblef.a is not writable` or `mv: lef.tab.c: No such file or
   directory`: that vendored Makefile's `install`/`release` targets race
   under a parallel jobserver. `CMakeLists.txt` already forces the
   `ExternalProject_Add(lef_lib ...)` step to run with
   `--unset=MAKEFLAGS make -j1` — if this regresses, check that flag hasn't
   been dropped rather than reaching for `-j1` on the whole outer build.

7. Report build/test failures concisely — file:line and the actual error,
   not the full compiler log. Per this project's requirements, benchmark
   before changing anything for performance reasons rather than guessing.

8. **Coverage** (line + branch, off by default): reconfigure with
   `-DENABLE_COVERAGE=ON`, then `cmake --build build --target coverage`.
   Prints a `llvm-cov report --show-branch-summary` table and writes
   `build/coverage/lcov.info`. Requires Clang + `llvm-profdata`/`llvm-cov`
   (auto-resolved via `xcrun` on macOS).

9. **Benchmarks** (Release builds only): `pipeline_benchmarks` (per stage,
   over the `aes_scaling_*` tiling fixture in `test_data/`),
   `pipeline_stage_benchmark` (+ `scripts/pipeline_stage_benchmark.py`),
   `resolver_profile` (+ `scripts/resolver_profile.py`), `selection_profile`,
   `native_format_profile`, `spatial_index_benchmark`; tools
   `generate_tiled_design` and `lef_roundtrip_diff`. When comparing, use
   `--benchmark_repetitions=5 --benchmark_report_aggregates_only=true`.
   Results history: `plans/BENCHMARKS.md`,
   `plans/PIPELINE_REFACTOR_BENCHMARK_RESULTS.md`.
