# Contributing to Layout Engine

Layout Engine is alpha software. Bug reports and pull requests are welcome.

## Reporting a bug or asking for a feature

Open a [GitHub issue](../../issues). For a bug, include:

- the version `le_shell` prints when it starts, and your Linux distribution
- the commands that show the bug, and what you expected instead
- the smallest input that shows it. Issues are public, so don't attach a
  PDK, a cell library or a design you may not share: a small made-up
  LEF, DEF or Verilog file is best.

## Making a change

1. For anything larger than a small fix, open an issue first, so we can agree
   on the approach before you write it.
2. Branch from an up-to-date `main`, named `<issue>-<short-slug>`, such as
   `12-fix-ruler-units`.
3. Build and run the tests ([docs/BUILD.md](docs/BUILD.md)):

   ```
   cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
   cmake --build build -j4
   ctest --test-dir build --output-on-failure
   ```

4. Open a pull request against `main`. Say what changes for the user, why,
   and how you tested it. Put `Fixes #<issue>` in the commit that completes
   the issue. CI must pass before it is merged.

What we look for in a change:

- **Tests** come with the code they cover, in the module's `tests/`
  directory. A bug fix has a test that fails without it.
- **Performance** choices are backed by a benchmark. Layout Engine targets
  Linux servers with little or no GPU, and designs with millions of objects.
- **Commit messages** explain why the change was made.
- **Comments** describe how the code works now, not its history.
- **`src/lefdef/`** is a vendored parser: don't edit it.

[CLAUDE.md](CLAUDE.md) describes the code's layout and the rules that cross
modules, and `.claude/rules/` has each module's details. They are written for
AI agents, but are the reference for people too.

You can also extend Layout Engine without changing it: see
[docs/EXTENSION_SDK.md](docs/EXTENSION_SDK.md).

## License

Contributions are accepted under the [Apache License 2.0](LICENSE), the
license Layout Engine is under. By opening a pull request you agree to that,
and confirm you have the right to contribute the work. There is no separate
agreement to sign.

## Conduct

Everyone taking part follows the [code of conduct](CODE_OF_CONDUCT.md).
