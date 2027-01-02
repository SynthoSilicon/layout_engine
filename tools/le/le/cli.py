"""The `le` command line: init, add, remove, trust, install, update, list, shell, bundle, doctor, toolchain,
and the authoring commands new-extension, agents, test, makemigration and check."""

import argparse
import os
import sys
from pathlib import Path
from typing import List, Optional

from le import agents, authoring, build, doctor, install as installer, licenses, lock as lockfile, project as projectfile, releases, sources, toolchain as toolchains


class CliError(Exception):
    pass


def find_root(start: Path) -> Path:
    """The nearest directory, from `start` up, holding le_project.toml."""
    for directory in [start, *start.parents]:
        if (directory / projectfile.PROJECT_FILE).is_file():
            return directory
    raise CliError(f"no {projectfile.PROJECT_FILE} here or above - run `le init` first")


def _edit(root: Path, edit) -> None:
    path = root / projectfile.PROJECT_FILE
    text = edit(path.read_text())
    previous = path.read_text()
    path.write_text(text)
    try:
        projectfile.load(root)  # refuse an edit that leaves the file invalid
    except projectfile.ProjectError:
        path.write_text(previous)
        raise


def cmd_init(args) -> int:
    root = Path(args.directory).resolve()
    license_files = licenses.files(args.license, args.copyright, args.name or root.name)
    licenses.check_absent(root, license_files)
    root.mkdir(parents=True, exist_ok=True)
    path = root / projectfile.PROJECT_FILE
    if path.exists():
        raise CliError(f"{path} already exists")
    if args.layout_engine_path:
        if args.layout_engine_github or args.layout_engine_rev:
            raise CliError("--layout-engine-path takes no --layout-engine-github or --layout-engine-rev")
        layout_engine = {"path": os.path.relpath(Path(args.layout_engine_path).resolve(), root)}
    elif args.layout_engine_rev:
        # Only release tags carry Layout Engine's release key, so a development commit is accepted unsigned.
        layout_engine = {"github": args.layout_engine_github or "SynthoSilicon/layout_engine", "rev": args.layout_engine_rev,
                         "allow_unsigned": True}
    elif args.layout_engine_github:
        raise CliError("--layout-engine-github needs --layout-engine-rev")
    else:
        major, minor, _ = installer.own_layout_engine_version().split(".")
        layout_engine = {"github": "SynthoSilicon/layout_engine", "version": f">={major}.{minor}, <{major}.{int(minor) + 1}"}
    path.write_text(projectfile.template(args.name or root.name, layout_engine))
    gitignore = root / ".gitignore"
    existing = gitignore.read_text() if gitignore.exists() else ""
    if ".le/" not in existing.splitlines():
        gitignore.write_text(existing + ("" if existing.endswith("\n") or not existing else "\n") + ".le/\n")
    licenses.write(root, license_files)
    print(f"le: created {path}")
    return 0


def cmd_add(args) -> int:
    root = find_root(Path.cwd())
    if args.path:
        if args.subdir:
            raise CliError("--subdir is for --github: put it in --path")
        # Checked now, so a wrong path fails here rather than at the next build.
        manifest = installer.extension_manifest.load(Path(args.path).resolve())
        if manifest.name != args.name:
            raise CliError(f"{args.path}: its manifest names it {manifest.name}, not {args.name}")
        entry = {"path": os.path.relpath(Path(args.path).resolve(), root)}
    else:
        if not (args.tag or args.rev or args.version):
            raise CliError("a --github source needs --tag, --rev or --version")
        pin = {"tag": args.tag} if args.tag else {"rev": args.rev} if args.rev else {"version": args.version}
        entry = {"github": args.github, **({"subdir": args.subdir} if args.subdir else {}), **pin}
        if args.publisher:
            entry["publisher"] = args.publisher
        if args.allow_unsigned:
            entry["allow_unsigned"] = True
    _edit(root, lambda text: projectfile.set_entry(text, "extensions", args.name, projectfile.inline_table(entry)))
    print(f"le: added {args.name} - `le shell`, `le test` or `le install` builds it")
    return 0


def cmd_remove(args) -> int:
    root = find_root(Path.cwd())
    users = [name for name in projectfile.load(root).extensions if name != args.name and args.name in _dependencies(root, name)]
    if users:
        raise CliError(f"{', '.join(users)} depend{'s' if len(users) == 1 else ''} on {args.name} - remove {'it' if len(users) == 1 else 'them'} first")
    _edit(root, lambda text: projectfile.remove_entry(text, "extensions", args.name))
    print(f"le: removed {args.name}")
    return 0


def _dependencies(root: Path, name: str) -> List[str]:
    """What extension `name` depends on: a path extension's manifest says now; otherwise the lock, if it was installed."""
    source = projectfile.load(root).extensions[name]
    if source.path is not None:
        try:
            return list(installer.extension_manifest.load(source.path).dependencies)
        except installer.extension_manifest.ManifestError:
            return []
    lock = lockfile.load(root)
    entry = lock.extension(name) if lock is not None else None
    return entry.dependencies if entry is not None else []


def cmd_trust(args) -> int:
    root = find_root(Path.cwd())
    key = Path(args.key[1:]).read_text().strip() if args.key.startswith("@") else args.key.strip()
    if not key.startswith("ssh-"):
        raise CliError("expected an SSH public key (ssh-ed25519 AAAA...) or @file")
    keys = projectfile.load(root).trust.get(args.publisher, [])
    if key not in keys:
        keys = keys + [key]
    value = "[" + ", ".join(projectfile._quote(k) for k in keys) + "]"
    _edit(root, lambda text: projectfile.set_entry(text, "trust", args.publisher, value))
    print(f"le: {args.publisher} now has {len(keys)} trusted key{'s' if len(keys) != 1 else ''}")
    return 0


def cmd_doctor(args) -> int:
    cmake_args: List[str] = []
    uses_toolchain = False
    if args.source:
        source_build, why = True, "--source"
    else:
        try:
            root = find_root(Path.cwd())
        except CliError:
            source_build, why = True, "not in a project, so everything a source build needs"
        else:
            source_build, why = installer.needs_source_build(root)
            project = projectfile.load(root)
            cmake_args, uses_toolchain = project.cmake_args, project.toolchain
    what = "a release bundle" if not source_build else "a source build with le's toolchain" if uses_toolchain else "a source build"
    print(f"le: checking for {what} ({why})")
    return 0 if doctor.run(source_build, cmake_args, toolchain=uses_toolchain) else 1


def cmd_toolchain(args) -> int:
    root = find_root(Path.cwd())
    if args.off:
        if projectfile.load(root).toolchain:
            _edit(root, lambda text: projectfile.remove_entry(text, "build", "toolchain"))
        print("le: the project builds with this machine's own compilers and libraries now (the next build starts afresh)")
        return 0
    _edit(root, lambda text: projectfile.set_entry(text, "build", "toolchain", "true"))
    print("le: the project builds with le's toolchain now ([build] toolchain = true)")
    return _install(root, None, False)


def _install(root: Path, update, allow_downgrade: bool) -> int:
    le_shell = installer.install(root, update, allow_downgrade)
    print(f"le: ready - `le shell` runs {le_shell}")
    return 0


def cmd_install(args) -> int:
    return _install(find_root(Path.cwd()), None, args.allow_downgrade)


def cmd_update(args) -> int:
    return _install(find_root(Path.cwd()), set(args.names), args.allow_downgrade)


def cmd_list(args) -> int:
    root = find_root(Path.cwd())
    lock = lockfile.load(root)
    if lock is None:
        raise CliError("nothing installed yet - run `le install`")
    how = {"release": "release", "sdk": "prebuilt SDK"}.get(lock.layout_engine_bundle, "built from source")
    print(f"layout_engine {lock.layout_engine_version}  ({how})  {lock.layout_engine.describe()}")
    for e in lock.extensions:
        print(f"{e.name} {e.version}  {e.tier}  {e.locked.describe()}")
    return 0


def cmd_shell(args) -> int:
    root = find_root(Path.cwd())
    command = _installed_shell(root)
    os.execv(command[0], [*command, *args.args])
    return 0  # not reached


def _installed_shell(root: Path) -> List[str]:
    command = installer.shell_command(root)
    if command is None:
        _install(root, None, False)
        command = installer.shell_command(root)
    return command


def cmd_bundle(args) -> int:
    root = find_root(Path.cwd())
    _installed_shell(root)
    destination = installer.export_bundle(root, Path(args.directory).resolve())
    print(f"le: bundled into {destination} - run {destination / 'le_shell'}")
    return 0


def cmd_new_extension(args) -> int:
    license_files = licenses.files(args.license, args.copyright, args.name)
    directory = authoring.new_extension(args.name, Path(args.directory or args.name).resolve(), args.template, args.prefix, args.description)
    licenses.write(directory, license_files)
    print(f"le: created {directory}")
    if not license_files:
        print("le: it has no license, so nobody else may use it - add a LICENSE file before sharing it (`--license` writes one)")
    try:
        root = find_root(Path.cwd())
    except CliError:
        root = None
    if root is not None:
        print(f"le: next: `le add {args.name} --path {os.path.relpath(directory, root)}` (in {root}), then `le test {args.name}`")
    else:
        print("le: next, make this directory a project (see docs/EXTENSION_SDK.md) and add it:")
        print(f"le:   `le init --layout-engine-path <layout_engine checkout>`, then `le add {args.name} --path {os.path.relpath(directory)}`")
    return 0


def cmd_agents(args) -> int:
    directory = Path(args.directory).resolve()
    manifest = installer.extension_manifest.load(directory)
    version = installer.own_layout_engine_version()
    result = agents.refresh(directory, authoring.own_agents_sources(), manifest.name, manifest.prefix, version, create=True)
    if result == agents.UNMARKED:
        raise CliError(f"{directory / agents.AGENTS} has no intact le:sdk section to update - put the guide back between one "
                       "`<!-- le:sdk begin -->` and `<!-- le:sdk end -->` line, or move the file aside to write a new one")
    print({agents.CREATED: f"le: wrote {agents.AGENTS} and {agents.CLAUDE} for Layout Engine {version}",
           agents.UPDATED: f"le: updated {agents.AGENTS}'s SDK guide for Layout Engine {version}",
           agents.CURRENT: f"le: {agents.AGENTS}'s SDK guide is current for Layout Engine {version}"}[result])
    try:
        root = find_root(Path.cwd())
    except CliError:
        return 0
    lock = lockfile.load(root)
    if lock is not None and lock.layout_engine_version != version:
        print(f"le: this project uses Layout Engine {lock.layout_engine_version}: `le install` rewrites the guide for that "
              "version if the project adds this extension with --path")
    return 0


def cmd_test(args) -> int:
    root = find_root(Path.cwd())
    return authoring.run_tests(root, args.names, _installed_shell(root))


def cmd_makemigration(args) -> int:
    root = find_root(Path.cwd())
    return authoring.make_migration(root, args.extension, args.name, args.non_interactive)


def cmd_check(args) -> int:
    root = find_root(Path.cwd())
    return authoring.check(_installed_shell(root), Path(args.file))


class _VersionAction(argparse.Action):
    """`--version`: like argparse's own, but reads the version only when asked, and exits before a subcommand is required."""

    def __init__(self, option_strings, dest, help=None):
        super().__init__(option_strings, dest, nargs=0, default=argparse.SUPPRESS, help=help)

    def __call__(self, parser, namespace, values, option_string=None):
        print(f"le {installer.own_layout_engine_version()}")
        parser.exit()


def _add_license_options(s: argparse.ArgumentParser) -> None:
    s.add_argument("--license", choices=licenses.LICENSES, help="write this LICENSE (default: none is written)")
    s.add_argument("--copyright", metavar="NAME", help="the license's copyright holder (default: git's user.name)")


def parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(prog="le", description="The Layout Engine package manager.")
    p.add_argument("--version", action=_VersionAction, help="print le's version and exit")
    sub = p.add_subparsers(dest="command", required=True)

    s = sub.add_parser("init", help="create le_project.toml in a directory")
    s.add_argument("directory", nargs="?", default=".")
    s.add_argument("--name", help="project name (default: the directory's)")
    s.add_argument("--layout-engine-path", help="build a local Layout Engine checkout instead of a release tag")
    s.add_argument("--layout-engine-rev", metavar="REV",
                   help="build Layout Engine at this commit or branch, unsigned (to test before a release)")
    s.add_argument("--layout-engine-github", metavar="OWNER/REPO",
                   help="the repo --layout-engine-rev is in (default SynthoSilicon/layout_engine)")
    _add_license_options(s)
    s.set_defaults(func=cmd_init)

    s = sub.add_parser("add", help="add an extension to le_project.toml (the next shell/test/install builds it)")
    s.add_argument("name")
    where = s.add_mutually_exclusive_group(required=True)
    where.add_argument("--github", metavar="OWNER/REPO")
    where.add_argument("--path", metavar="DIR")
    s.add_argument("--subdir", metavar="DIR", help="the extension's directory in the GitHub repository, if it isn't at its root")
    pin = s.add_mutually_exclusive_group()
    pin.add_argument("--tag")
    pin.add_argument("--rev")
    pin.add_argument("--version", help='a range matched against vX.Y.Z tags, e.g. ">=1.4, <2"')
    s.add_argument("--publisher", help="whose key in [trust] signs it (github sources)")
    s.add_argument("--allow-unsigned", action="store_true", help="accept it unsigned - for development only")
    s.set_defaults(func=cmd_add)

    s = sub.add_parser("remove", help="remove an extension from le_project.toml")
    s.add_argument("name")
    s.set_defaults(func=cmd_remove)

    s = sub.add_parser("trust", help="trust an SSH key to sign a publisher's releases")
    s.add_argument("publisher")
    s.add_argument("key", help="the public key, or @file")
    s.set_defaults(func=cmd_trust)

    s = sub.add_parser("install", help="install what the lock (or le_project.toml) says")
    s.add_argument("--allow-downgrade", action="store_true", help="accept a lower version than the lock has")
    s.set_defaults(func=cmd_install)

    s = sub.add_parser("update", help="re-resolve entries ignoring the lock (all if none named), then install")
    s.add_argument("names", nargs="*")
    s.add_argument("--allow-downgrade", action="store_true", help="accept a lower version than the lock has")
    s.set_defaults(func=cmd_update)

    s = sub.add_parser("list", help="what's installed")
    s.set_defaults(func=cmd_list)

    s = sub.add_parser("shell", help="run the project's le_shell (installing first if needed)")
    s.add_argument("args", nargs=argparse.REMAINDER)
    s.set_defaults(func=cmd_shell)

    s = sub.add_parser("bundle", help="copy the installed project into a self-contained directory, e.g. for deployment")
    s.add_argument("directory", help="where to put it (new, or empty)")
    s.set_defaults(func=cmd_bundle)

    s = sub.add_parser("doctor", help="check this machine has what the project needs to build")
    s.add_argument("--source", action="store_true", help="check for a source build whatever the project needs")
    s.set_defaults(func=cmd_doctor)

    s = sub.add_parser("toolchain", help="build the project with le's own toolchain (no system compilers or root needed), then install")
    s.add_argument("--off", action="store_true", help="go back to this machine's own compilers and libraries")
    s.set_defaults(func=cmd_toolchain)

    s = sub.add_parser("new-extension", help="create an extension directory from a template")
    s.add_argument("name", help="snake_case, e.g. acme_router")
    s.add_argument(
        "--template",
        choices=list(authoring.TEMPLATES),
        default=authoring.DEFAULT_TEMPLATE,
        help="; ".join(f"{key}: {what}" for key, what in authoring.TEMPLATES.items()) + f" (default: {authoring.DEFAULT_TEMPLATE})",
    )
    s.add_argument("--prefix", help="PascalCase prefix for its classes and purposes (default: from the name, e.g. AcmeRouter)")
    s.add_argument("--description", help="the manifest's description")
    s.add_argument("--directory", help="where to create it (default: ./<name>)")
    _add_license_options(s)
    s.set_defaults(func=cmd_new_extension)

    s = sub.add_parser("agents", help="write or update an extension's AGENTS.md and CLAUDE.md, instructions for AI coding agents")
    s.add_argument("directory", nargs="?", default=".", help="the extension's directory (default: here)")
    s.set_defaults(func=cmd_agents)

    s = sub.add_parser("test", help="build and run extensions' tests (all if none named)")
    s.add_argument("names", nargs="*")
    s.set_defaults(func=cmd_test)

    s = sub.add_parser("makemigration", help="draft a path extension's next schema migration")
    s.add_argument("extension")
    s.add_argument("--name", required=True, help="what changed, e.g. note_text_to_body")
    s.add_argument("--non-interactive", action="store_true", help="leave possible renames as TODOs instead of asking")
    s.set_defaults(func=cmd_makemigration)

    s = sub.add_parser("check", help="whether a .led file's extensions load in this project")
    s.add_argument("file")
    s.set_defaults(func=cmd_check)
    return p


def main(argv: Optional[List[str]] = None) -> int:
    args = parser().parse_args(argv)
    try:
        return args.func(args)
    except (
        CliError,
        projectfile.ProjectError,
        lockfile.LockError,
        sources.SourceError,
        installer.InstallError,
        build.BuildError,
        toolchains.ToolchainError,
        releases.ReleaseError,
        authoring.AuthoringError,
        licenses.LicenseError,
        authoring.extension_manifest.ManifestError,
    ) as e:
        print(f"le: error: {e}", file=sys.stderr)
        return 1
