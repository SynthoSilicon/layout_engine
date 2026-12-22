"""
End to end: `le` builds a real project from this checkout - hello_ext from a
local path, script_ext (the tcl template) from a signed tag on a fake GitHub,
my_ext from `le new-extension --template full`, as a superbuild embedding Layout Engine with add_subdirectory
(the route users write by hand too) - runs their commands through `le shell`, then edits the path
extension and checks `le shell` rebuilds, and that a missing return in it
fails the build. `le bundle` copies each project
into a directory that runs on its own after being moved. `le test` runs my_ext's and
script_ext's tests, and `le check` reads a file of my_ext's objects before
and after a schema change drafted by `le makemigration`. Then a script-only
project gets a signed release bundle (this build reconfigured with no
extensions, signed with a test key), runs script_ext and its test with no
compiler or cmake on PATH, and `le check` finds hello_ext missing. Slow (it builds Layout Engine), so it's a ctest
only when LE_TEST_PACKAGE_MANAGER is ON. A second project of another build
type then configures from the shared dependency sources without downloading
any or touching the first project's dependency builds. LE_DEPS_DIR sets the
shared source cache (ctest points it into its build tree).

With LE_INTEGRATION_TOOLCHAIN=1 the project builds with `le toolchain`
instead of the host's compilers and libraries, as on a machine with none
(CI runs it in a stock Rocky Linux 8 container, whose ssh-keygen is too
old for signatures, so le makes its own): only Python, git, tar and
OpenSSH come from the host. LE_BUILD_JOBS caps every build's jobs.

    python3 tools/le/tests/integration_test.py <layout_engine source dir>
"""

import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from le import build, sources, toolchain as toolchains  # noqa: E402
from tests import helpers  # noqa: E402


def le(project: Path, *args: str, path: str = None, expect_failure: bool = False) -> str:
    env = {**os.environ, "PYTHONPATH": str(Path(__file__).resolve().parents[1])}
    if path is not None:
        env["PATH"] = path
    started = time.monotonic()
    result = subprocess.run([sys.executable, "-m", "le", *args], cwd=project, capture_output=True, text=True, env=env)
    # Each step's time in the log, so a slow run shows where it went.
    print(f"[{time.monotonic() - started:6.1f}s] le {' '.join(args)}", flush=True)
    if (result.returncode != 0) != expect_failure:
        raise SystemExit(f"le {' '.join(args)} {'succeeded' if expect_failure else 'failed'}:\n{result.stdout}\n{result.stderr}")
    return result.stdout


def run_bundle(project: Path, destination: Path, script: Path, expected: str, path: str = None) -> None:
    """`le bundle`, then the copy - moved away from the project - runs the script on its own."""
    le(project, "bundle", str(destination), path=path)
    moved = destination.parent / (destination.name + "_moved")
    destination.rename(moved)
    result = subprocess.run([str(moved / "le_shell"), str(script)], capture_output=True, text=True, cwd=moved.parent)
    if result.returncode != 0 or expected not in result.stdout:
        raise SystemExit(f"the bundle in {moved} didn't run the script:\n{result.stdout}\n{result.stderr}")


USE_TOOLCHAIN = os.environ.get("LE_INTEGRATION_TOOLCHAIN") == "1"


def project_toolchain(source: Path):
    """The toolchain the projects build with in this run, if any."""
    return toolchains.ensure(source) if USE_TOOLCHAIN else None


def run_tool(command, source: Path) -> None:
    """A build command, inside the toolchain when the run uses one."""
    toolchain = project_toolchain(source)
    started = time.monotonic()
    helpers.run(*(toolchain.wrap(command) if toolchain is not None else command))
    print(f"[{time.monotonic() - started:6.1f}s] {' '.join(command[:2])}", flush=True)


def has_line(out: str, *words: str) -> bool:
    return any(line.split()[: len(words)] == list(words) for line in out.splitlines())


def main() -> int:
    source = Path(sys.argv[1]).resolve()
    github = helpers.FakeGithub()
    try:
        root = github.root
        key = helpers.make_key(root, "acme")

        # The tcl template, published as acme/script_ext with a signed tag.
        work = root / "work" / "script_ext"
        shutil.copytree(source / "examples" / "templates" / "tcl", work)
        helpers.run("git", "init", "-q", cwd=work)
        helpers.git_commit_all(work, "script_ext 0.1.0")
        helpers.git_tag(work, "v0.1.0", key)
        github.publish(work, "acme/script_ext")

        # hello_ext as a local path copy we can edit.
        hello_ext = root / "hello_ext"
        shutil.copytree(source / "examples" / "extensions" / "hello_ext", hello_ext)

        project = root / "project"
        le(root, "init", str(project), "--layout-engine-path", str(source))
        le(project, "trust", "acme", "@" + str(key) + ".pub")
        le(project, "add", "script_ext", "--github", "acme/script_ext", "--tag", "v0.1.0", "--publisher", "acme")
        my_ext = root / "my_ext"
        le(root, "new-extension", "my_ext", "--template", "full", "--directory", str(my_ext),
           "--license", "apache-2.0", "--copyright", "Acme")
        le(project, "add", "my_ext", "--path", str(my_ext))
        le(project, "add", "hello_ext", "--path", str(hello_ext))
        if USE_TOOLCHAIN:
            out = le(project, "toolchain")
            if "builds with le's toolchain" not in out:
                raise SystemExit(f"le toolchain didn't switch the project over:\n{out}")

        script = project / "check.tcl"
        script.write_text(
            'if {[script_ext_greet world] ne "Hello, world!"} { error "script_ext_greet" }\n'
            "hello_add_library world\n"
            'if {[hello_library_count] != 1} { error "hello_library_count" }\n'
            "puts [hello_ext_info]\n"
        )
        out = le(project, "shell", str(script))
        if "hello_ext 0.1.0" not in out:
            raise SystemExit(f"unexpected le shell output:\n{out}")
        run_bundle(project, root / "deployed", script, "hello_ext 0.1.0")
        for name in ("LICENSE", "NOTICE"):
            if not list(root.glob(f"deployed*/ext/my_ext/{name}")):
                raise SystemExit(f"le bundle left out my_ext's {name}")

        # Edit the path extension's procs: `le shell` notices and rebuilds.
        procs = hello_ext / "tcl" / "hello_ext.tcl"
        procs.write_text(procs.read_text() + '\nproc hello_ext_edited {} { return "edited" }\n')
        script.write_text('puts [hello_ext_edited]\n')
        out = le(project, "shell", str(script))
        if "edited" not in out:
            raise SystemExit(f"the edit wasn't picked up:\n{out}")

        # A missing return in extension code fails the build, naming it.
        source_file = hello_ext / "src" / "hello.cpp"
        original = source_file.read_text()
        source_file.write_text(original + "\nbool hello_ext_missing_return(int value)\n{\n    if (value < 0)\n        return false;\n}\n")
        env = {**os.environ, "PYTHONPATH": str(Path(__file__).resolve().parents[1])}
        result = subprocess.run([sys.executable, "-m", "le", "shell", str(script)], cwd=project,
                                capture_output=True, text=True, env=env)
        out = result.stdout + result.stderr
        if result.returncode == 0 or "return-type" not in out:
            raise SystemExit(f"a missing return should fail the build with -Werror=return-type:\n{out}")
        source_file.write_text(original)

        # codegen ran on le's own Python environment (the toolchain's, with
        # one), not the system's.
        configured = (project / ".le" / "build" / "CMakeCache.txt").read_text()
        python = next(line.split("=", 1)[1] for line in configured.splitlines() if line.startswith("Python3_EXECUTABLE:"))
        expected = sources.cache_dir() / ("toolchain" if USE_TOOLCHAIN else "python")
        if not Path(python).is_relative_to(expected):
            raise SystemExit(f"the build used {python}, not le's Python under {expected}")

        # With the toolchain, only what making it needs; else a source build's prerequisites.
        out = le(project, "doctor")
        if not has_line(out, "ok", *(("CA", "certificates") if USE_TOOLCHAIN else ("cmake",))):
            raise SystemExit(f"le doctor should check what this project's build needs:\n{out}")

        listing = le(project, "list")
        for expected in ("hello_ext 0.1.0", "script_ext 0.1.0", "github:acme/script_ext@", "signed SHA256:"):
            if expected not in listing:
                raise SystemExit(f"le list is missing {expected!r}:\n{listing}")

        authoring(project, my_ext)
        shares_sources_only(source, root, project / ".le" / "build")
        release_project(source, github, project / ".le" / "build", key)
        print("le integration test passed")
        return 0
    finally:
        github.close()


def shares_sources_only(source: Path, root: Path, first_build: Path) -> None:
    """A second project, of another build type, takes every dependency source
    from the cache and leaves the first project's dependency builds alone."""

    def dependency_builds() -> dict:
        return {str(p): p.stat().st_mtime_ns for d in (first_build / "_deps").glob("*-build") for p in d.rglob("*") if p.is_file()}

    before = dependency_builds()
    second = build.configure(source, [], root / "second_project" / ".le", "Debug", None, project_toolchain(source))
    if dependency_builds() != before:
        raise SystemExit("configuring a second project touched the first project's dependency builds")
    listing = json.loads((second / "layout_engine" / "le_fetched_sources.json").read_text())
    cache = build.source_cache_dir().resolve()
    downloaded = [d["name"] for d in listing if not Path(d["source_dir"]).resolve().is_relative_to(cache)]
    # A dependency declared by another dependency, not through le_fetch_declare,
    # would be missing from the listing but downloaded into _deps all the same.
    downloaded += [d.name for d in (second / "_deps").glob("*-src")]
    if not listing or downloaded:
        raise SystemExit(f"the second project downloaded {downloaded} instead of using the shared sources")


AUTHOR_FIELD = '                Field(name="author", description="Who placed the marker", type="str", is_optional=True, example="Ada"),\n'


def authoring(project: Path, my_ext: Path) -> None:
    """The authoring loop on the new extension: test, write a file, change the schema, check the file."""
    out = le(project, "test", "my_ext", "script_ext")
    for expected in ("my_ext.MyExtExt.", "my_ext.my_ext_test", "script_ext.script_ext_test", "100% tests passed"):
        if expected not in out:
            raise SystemExit(f"le test output is missing {expected!r}:\n{out}")

    led = project / "markers.led"
    script = project / "write.tcl"
    script.write_text(
        "create_design -library [create_library -name lib1] -name top\n"
        f"create_my_ext_marker -layout [create_layout -design design:top] -name m1\nwrite_db {{{led}}}\n"
    )
    le(project, "shell", str(script))
    out = le(project, "check", str(led))
    if not has_line(out, "my_ext", "matches"):
        raise SystemExit(f"le check should say my_ext matches:\n{out}")

    # A new optional field on MyExtMarker: a schema change needing a migration.
    schema = my_ext / "schema_ext.py"
    text = schema.read_text().replace('VERSION = "0.1.0"', 'VERSION = "0.2.0"')
    fields = text.index("            fields=[\n", text.index('name="MyExtMarker"')) + len("            fields=[\n")
    schema.write_text(text[:fields] + AUTHOR_FIELD + text[fields:])
    le(project, "makemigration", "my_ext", "--name", "marker_author", "--non-interactive")
    if len(list((my_ext / "migrations").glob("*_marker_author.py"))) != 1:
        raise SystemExit(f"le makemigration wrote no migration: {sorted((my_ext / 'migrations').glob('*'))}")
    out = le(project, "check", str(led))  # rebuilds with the new schema first
    if not has_line(out, "my_ext", "will", "migrate"):
        raise SystemExit(f"le check should say my_ext will migrate:\n{out}")


def release_project(source: Path, github: helpers.FakeGithub, build_dir: Path, acme_key: Path) -> None:
    """A script-only project on a signed release bundle, with no build tools on PATH."""
    root = github.root
    version, _ = build.layout_engine_versions(source)
    run_tool(["cmake", "-S", str(build_dir.parent / "superbuild"), "-B", str(build_dir), "-DLE_EXTENSION_DIRS="], source)
    run_tool(["cmake", "--build", str(build_dir), "--target", "le_shell", "le_tcl", "-j", str(build.default_jobs(None))], source)
    bundle = root / "release_bundle"
    run_tool(["cmake", "--install", str(build_dir), "--component", "bundle", "--prefix", str(bundle)], source)
    release_key = helpers.make_key(root, "release")
    helpers.fake_release(github, release_key, version, bundle=bundle)

    # Only what `le` needs for a release: git, ssh-keygen and tar.
    tools = root / "tools"
    tools.mkdir()
    for tool in ("git", "ssh-keygen", "tar"):
        (tools / tool).symlink_to(shutil.which(tool))
    major, minor, _ = version.split(".")
    project = root / "release_project"
    le(root, "init", str(project), path=str(tools))
    text = (project / "le_project.toml").read_text()
    if f'version = ">={major}.{minor}, <{major}.{int(minor) + 1}"' not in text:
        raise SystemExit(f"le init didn't default to this version's range:\n{text}")
    le(project, "trust", "acme", "@" + str(acme_key) + ".pub", path=str(tools))
    le(project, "add", "script_ext", "--github", "acme/script_ext", "--version", ">=0.1", "--publisher", "acme", path=str(tools))
    script = project / "check.tcl"
    script.write_text('puts [script_ext_greet release]\n')
    out = le(project, "shell", str(script), path=str(tools))
    if "Hello, release!" not in out:
        raise SystemExit(f"unexpected le shell output from the release:\n{out}")
    run_bundle(project, root / "deployed_release", script, "Hello, release!", path=str(tools))
    out = le(project, "test", path=str(tools))
    if "1 tests passed" not in out:
        raise SystemExit(f"unexpected le test output from the release:\n{out}")
    golden = source / "examples" / "extensions" / "hello_ext" / "tests" / "golden" / "0.1.0" / "notes.led"
    out = le(project, "check", str(golden), path=str(tools), expect_failure=True)
    if not has_line(out, "hello_ext", "missing"):
        raise SystemExit(f"le check should say hello_ext is missing:\n{out}")
    listing = le(project, "list", path=str(tools))
    if "release" not in listing:
        raise SystemExit(f"le list doesn't show the release:\n{listing}")


if __name__ == "__main__":
    sys.exit(main())
