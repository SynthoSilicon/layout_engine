"""Resolution, signatures and the lock, with the build itself replaced by a recorder."""

import contextlib
import io
import json
import os
import subprocess
import unittest
from pathlib import Path
from unittest import mock

from le import agents, authoring, build, cli, doctor, install as installer, lock as lockfile, project as projectfile, toolchain as toolchains
from tests import helpers

REPO = Path(__file__).resolve().parents[3]


class Recorder:
    """Stands in for build.build: remembers what it was asked to build and fakes a bundle."""

    def __init__(self):
        self.calls = []

    def __call__(self, le_source, extension_dirs, state_dir, build_type, jobs, startup, cmake_args=None, toolchain=None):
        self.calls.append({"le_source": le_source, "extension_dirs": list(extension_dirs), "startup": startup, "cmake_args": cmake_args,
                           "toolchain": toolchain})
        bundle = state_dir / "bundle"
        bundle.mkdir(parents=True, exist_ok=True)
        (bundle / "le_shell").write_text("")
        (bundle / "extensions.json").write_text(json.dumps({"extensions": []}))
        return bundle


class TestInstall(unittest.TestCase):
    def setUp(self):
        self.github = helpers.FakeGithub()
        self.root = self.github.root
        self.keys = self.root / "keys"
        self.keys.mkdir()
        self.acme_key = helpers.make_key(self.keys, "acme")
        self.other_key = helpers.make_key(self.keys, "other")
        self.layout_engine = helpers.fake_layout_engine(self.root / "layout_engine")
        self.project = self.root / "project"
        self.recorder = Recorder()
        patcher = mock.patch.object(build, "build", self.recorder)
        patcher.start()
        self.addCleanup(patcher.stop)
        self.doctor_calls = []
        self.doctor_passes = True

        self.doctor_toolchain = []

        def fake_doctor(source_build, cmake_args=(), probe=None, out=print, toolchain=False):
            self.doctor_calls.append((source_build, list(cmake_args)))
            self.doctor_toolchain.append(toolchain)
            out("missing  swig >= 4.0  not found on PATH  -> apt install swig")
            return self.doctor_passes

        patcher = mock.patch.object(doctor, "run", fake_doctor)  # never probe this machine
        patcher.start()
        self.addCleanup(patcher.stop)
        self.addCleanup(self.github.close)
        self.le("init", str(self.project), "--layout-engine-path", str(self.layout_engine))
        self.cwd = os.getcwd()
        os.chdir(self.project)
        self.addCleanup(os.chdir, self.cwd)

    def add(self, *args) -> int:
        """`le add`, then `le install` (add only edits le_project.toml)."""
        code = self.le("add", *args)
        return code if code != 0 else self.le("install")

    def le(self, *args) -> int:
        err = io.StringIO()
        out = io.StringIO()
        with contextlib.redirect_stderr(err), contextlib.redirect_stdout(out):
            code = cli.main(list(args))
        self.last_error = err.getvalue()
        self.last_output = out.getvalue()
        return code

    def use_layout_engine(self, path: str):
        text = (self.project / projectfile.PROJECT_FILE).read_text()
        (self.project / projectfile.PROJECT_FILE).write_text(text.replace(f'path = "../layout_engine"', f'path = "{path}"'))

    def publish_extension(self, name, prefix, tag="v1.0.0", key=None, **manifest):
        """A git repo for extension `name`, tagged (signed with `key`, if given) and pushed to fake GitHub as acme/<name>."""
        work = self.root / "work" / name
        if not work.exists():
            work.mkdir(parents=True)
            helpers.run("git", "init", "-q", cwd=work)
        helpers.write_script_extension(work, name, prefix, version=tag.lstrip("v"), **manifest)
        helpers.git_commit_all(work, tag)
        helpers.git_tag(work, tag, key)
        self.github.publish(work, f"acme/{name}")
        return work

    def trust_acme(self):
        self.assertEqual(self.le("trust", "acme", "@" + str(self.acme_key) + ".pub"), 0, self.last_error)

    def test_path_and_signed_github_extensions_install_in_dependency_order(self):
        self.trust_acme()
        self.publish_extension("base", "Base", key=self.acme_key)
        local = helpers.write_script_extension(self.root / "local", "local", "Local", deps='base = ">=1.0"')
        self.assertEqual(self.le("add", "base", "--github", "acme/base", "--tag", "v1.0.0", "--publisher", "acme"), 0, self.last_error)
        self.assertEqual(self.add("local", "--path", str(local)), 0, self.last_error)

        lock = lockfile.load(self.project)
        self.assertEqual([e.name for e in lock.extensions], ["base", "local"])
        base = lock.extension("base")
        self.assertEqual(base.locked.source, "github:acme/base")
        self.assertTrue(base.locked.signer.startswith("SHA256:"))
        self.assertEqual(lock.extension("local").dependencies, ["base"])
        self.assertEqual(lock.layout_engine_version, "0.2.0")
        built = self.recorder.calls[-1]
        self.assertEqual(built["extension_dirs"], [self.project / ".le" / "src" / "base", local.resolve()])
        self.assertTrue((self.project / ".le" / "src" / "base" / "le_extension.toml").is_file())

    def test_a_github_extension_in_a_subdirectory(self):
        self.trust_acme()
        work = self.root / "work" / "tools"
        work.mkdir(parents=True)
        helpers.run("git", "init", "-q", cwd=work)
        helpers.write_script_extension(work / "ext" / "tool", "tool", "Tool")
        helpers.git_commit_all(work, "v1.0.0")
        helpers.git_tag(work, "v1.0.0", self.acme_key)
        self.github.publish(work, "acme/tools")
        pin = ("--github", "acme/tools", "--tag", "v1.0.0", "--publisher", "acme")
        self.assertEqual(self.add("tool", "--subdir", "ext/tool", *pin), 0, self.last_error)
        directory = self.project / ".le" / "src" / "tool" / "ext" / "tool"
        self.assertEqual(self.recorder.calls[-1]["extension_dirs"], [directory])
        self.assertEqual(lockfile.load(self.project).extension("tool").locked.tag, "v1.0.0")
        self.assertEqual(self.le("install"), 0, self.last_error)  # from the lock, with the source already there
        self.assertEqual(self.recorder.calls[-1]["extension_dirs"], [directory])

        # `le test` finds the extension there too.
        with mock.patch.object(authoring, "_run", lambda command, *args: commands.append(command) or 0):
            commands = []
            self.assertEqual(self.le("test", "tool"), 0, self.last_error)
        self.assertIn("tool_test_deps", commands[0])

        # Without the subdir, or with one the repository lacks, it's an error.
        self.assertEqual(self.add("tool", "--subdir", "elsewhere", *pin), 1)
        self.assertIn("has no directory elsewhere", self.last_error)
        self.assertEqual(self.add("tool", *pin), 1)  # no manifest at the repository's root
        self.assertEqual(self.le("add", "tool", "--path", str(directory), "--subdir", "x"), 1)
        self.assertIn("--subdir is for --github", self.last_error)

    def test_the_lock_is_replayed_and_a_moved_tag_is_refused(self):
        self.trust_acme()
        work = self.publish_extension("base", "Base", key=self.acme_key)
        self.assertEqual(self.add("base", "--github", "acme/base", "--tag", "v1.0.0", "--publisher", "acme"), 0, self.last_error)
        first = lockfile.load(self.project).extension("base").locked.rev

        # Re-point v1.0.0 at a new commit upstream: the locked install refuses it.
        (work / "tcl" / "base.tcl").write_text("proc base_hello {} { return changed }\n")
        helpers.git_commit_all(work, "change")
        helpers.run("git", "tag", "-d", "v1.0.0", cwd=work)
        helpers.git_tag(work, "v1.0.0", self.acme_key)
        self.github.publish(work, "acme/base")
        self.assertEqual(self.le("install"), 1)
        self.assertIn("the tag moved", self.last_error)

        # `le update` accepts it.
        self.assertEqual(self.le("update", "base"), 0, self.last_error)
        self.assertNotEqual(lockfile.load(self.project).extension("base").locked.rev, first)

    def test_unsigned_and_wrongly_signed_tags_are_refused(self):
        self.trust_acme()
        self.publish_extension("plain", "Plain")  # lightweight, unsigned tag
        self.publish_extension("forged", "Forged", key=self.other_key)
        self.assertEqual(self.add("plain", "--github", "acme/plain", "--tag", "v1.0.0", "--publisher", "acme"), 1)
        self.assertIn("isn't signed by a trusted key of acme", self.last_error)
        self.assertEqual(self.add("forged", "--github", "acme/forged", "--tag", "v1.0.0", "--publisher", "acme"), 1)
        self.assertIn("isn't signed by a trusted key of acme", self.last_error)
        self.assertEqual(self.recorder.calls, [])

    def test_a_missing_ssh_keygen_is_reported_clearly(self):
        self.trust_acme()
        self.publish_extension("base", "Base", key=self.acme_key)
        real_which = installer.sources.shutil.which

        def cant_make(*args):
            raise toolchains.ToolchainError("this machine has no CA certificates, which downloading the toolchain needs")

        # With no ssh-keygen of its own, le makes one; when it can't, it says why.
        with mock.patch.object(installer.sources.shutil, "which", lambda name: None if name == "ssh-keygen" else real_which(name)), \
                mock.patch.object(toolchains, "environment", cant_make):
            self.assertEqual(self.add("base", "--github", "acme/base", "--tag", "v1.0.0", "--publisher", "acme"), 1)
        self.assertIn("needs ssh-keygen from OpenSSH 8.1 or later", self.last_error)
        self.assertIn("no CA certificates", self.last_error)

    def test_allow_unsigned_is_recorded(self):
        self.publish_extension("plain", "Plain")
        self.assertEqual(self.add("plain", "--github", "acme/plain", "--tag", "v1.0.0", "--allow-unsigned"), 0, self.last_error)
        self.assertIn("installed unsigned", self.last_error)
        self.assertTrue(lockfile.load(self.project).extension("plain").locked.unsigned)

    def test_a_rev_pin_needs_a_signed_commit(self):
        self.trust_acme()
        work = self.publish_extension("base", "Base", key=self.acme_key)
        (work / "x").write_text("x")
        helpers.git_commit_all(work, "unsigned")
        self.github.publish(work, "acme/base")
        rev = subprocess.run(["git", "rev-parse", "HEAD"], cwd=work, capture_output=True, text=True).stdout.strip()
        self.assertEqual(self.add("base", "--github", "acme/base", "--rev", rev, "--publisher", "acme"), 1)
        self.assertIn(f"commit {rev}", self.last_error)
        (work / "y").write_text("y")
        helpers.git_commit_all(work, "signed", signing_key=self.acme_key)
        self.github.publish(work, "acme/base")
        rev = subprocess.run(["git", "rev-parse", "HEAD"], cwd=work, capture_output=True, text=True).stdout.strip()
        self.assertEqual(self.add("base", "--github", "acme/base", "--rev", rev, "--publisher", "acme"), 0, self.last_error)

    def test_an_unreleased_layout_engine_commit_builds_only_when_allowed_unsigned(self):
        release_key = helpers.make_key(self.keys, "release")
        helpers.fake_release(self.github, release_key)
        work = self.root / "work" / "layout_engine"
        helpers.fake_layout_engine(work, "0.3.1")
        helpers.git_commit_all(work, "unreleased")
        self.github.publish(work, "SynthoSilicon/layout_engine")
        rev = subprocess.run(["git", "rev-parse", "HEAD"], cwd=work, capture_output=True, text=True).stdout.strip()

        self.use_layout_engine("x")
        text = (self.project / projectfile.PROJECT_FILE).read_text()
        (self.project / projectfile.PROJECT_FILE).write_text(text.replace('path = "x"', f'github = "SynthoSilicon/layout_engine"\nrev = "{rev}"'))
        self.assertEqual(self.le("install"), 1)
        self.assertIn("allow_unsigned = true", self.last_error)

        other = self.root / "other"
        self.assertEqual(self.le("init", str(other), "--layout-engine-rev", "main"), 0, self.last_error)
        source = projectfile.load(other).layout_engine
        self.assertEqual((source.github, source.rev, source.allow_unsigned), ("SynthoSilicon/layout_engine", "main", True))
        os.chdir(other)
        self.assertEqual(self.le("install"), 0, self.last_error)
        self.assertIn("installed unsigned", self.last_error)
        self.assertIn("layout_engine 0.3.1", self.last_output)
        locked = lockfile.load(other).layout_engine
        self.assertEqual((locked.rev, locked.unsigned), (rev, True))
        self.assertEqual(self.recorder.calls[-1]["le_source"], other / ".le" / "src" / "layout_engine")

        (work / "x").write_text("x")
        helpers.git_commit_all(work, "moved on")
        self.github.publish(work, "SynthoSilicon/layout_engine")
        self.assertEqual(self.le("install"), 1)
        self.assertIn("the revision moved. Run `le update layout_engine`", self.last_error)
        self.assertEqual(self.le("update", "layout_engine"), 0, self.last_error)
        self.assertNotEqual(lockfile.load(other).layout_engine.rev, rev)

    def test_init_layout_engine_flags(self):
        self.assertEqual(self.le("init", str(self.root / "fork"), "--layout-engine-github", "me/layout_engine", "--layout-engine-rev", "abc123"),
                         0, self.last_error)
        self.assertEqual(projectfile.load(self.root / "fork").layout_engine.github, "me/layout_engine")
        self.assertEqual(self.le("init", str(self.root / "a"), "--layout-engine-github", "me/layout_engine"), 1)
        self.assertEqual(self.le("init", str(self.root / "b"), "--layout-engine-path", str(self.layout_engine), "--layout-engine-rev", "x"), 1)

    def test_incompatible_and_unlisted_extensions_are_refused(self):
        too_new = helpers.write_script_extension(self.root / "too_new", "too_new", "TooNew", layout_engine=">=0.3")
        self.assertEqual(self.add("too_new", "--path", str(too_new)), 1)
        self.assertIn("needs layout_engine >=0.3", self.last_error)
        self.le("remove", "too_new")
        needy = helpers.write_script_extension(self.root / "needy", "needy", "Needy", deps='missing = ">=1"')
        self.assertEqual(self.add("needy", "--path", str(needy)), 1)
        self.assertIn("depends on missing: add it", self.last_error)
        self.le("remove", "needy")
        misnamed = helpers.write_script_extension(self.root / "misnamed", "real_name", "Real")
        self.assertEqual(self.add("other_name", "--path", str(misnamed)), 1)
        self.assertIn("its manifest names it real_name", self.last_error)

    def test_remove_refuses_a_dependency_still_in_use(self):
        base = helpers.write_script_extension(self.root / "base", "base", "Base")
        user = helpers.write_script_extension(self.root / "user", "user", "User", deps='base = ">=1.0"')
        self.assertEqual(self.le("add", "base", "--path", str(base)), 0)
        self.assertEqual(self.add("user", "--path", str(user)), 0, self.last_error)
        self.assertEqual(self.le("remove", "base"), 1)
        self.assertIn("user depends on base", self.last_error)
        self.assertEqual(self.le("remove", "user"), 0, self.last_error)
        self.assertEqual(self.le("remove", "base"), 0, self.last_error)

    def test_cmake_args_reach_the_build(self):
        text = (self.project / "le_project.toml").read_text().replace('type = "Release"', 'type = "Release"\ncmake_args = ["-DLE_ENABLE_TRACY=OFF"]')
        (self.project / "le_project.toml").write_text(text)
        self.assertEqual(self.le("install"), 0, self.last_error)
        self.assertEqual(self.recorder.calls[-1]["cmake_args"], ["-DLE_ENABLE_TRACY=OFF"])

    def test_cmake_args_cant_set_what_le_does(self):
        for bad in ('["-DLE_EXTENSION_DIRS=/x"]', '["-DCMAKE_BUILD_TYPE=Debug"]', '"-DX=1"', "[1]"):
            text = (self.project / "le_project.toml").read_text()
            original = text
            (self.project / "le_project.toml").write_text(text.replace('type = "Release"', f'type = "Release"\ncmake_args = {bad}'))
            self.assertEqual(self.le("install"), 1, bad)
            self.assertIn("cmake_args", self.last_error)
            (self.project / "le_project.toml").write_text(original)

    def test_bundle_copies_the_build_with_its_startup_script(self):
        (self.project / "init.tcl").write_text("puts hi\n")
        text = (self.project / "le_project.toml").read_text().replace("[project]\n", '[project]\nstartup = "init.tcl"\n')
        (self.project / "le_project.toml").write_text(text)
        destination = self.root / "deploy"
        self.assertEqual(self.le("bundle", str(destination)), 0, self.last_error)
        self.assertTrue((destination / "le_shell").is_file())
        self.assertEqual((destination / "init.tcl").read_text(), "puts hi\n")
        self.assertEqual(json.loads((destination / "extensions.json").read_text())["startup"], "init.tcl")
        self.assertEqual(self.le("bundle", str(destination)), 1, "not over a non-empty directory")
        self.assertIn("isn't an empty directory", self.last_error)

    def test_add_and_remove_only_edit_the_project(self):
        ext = helpers.write_script_extension(self.root / "quiet", "quiet", "Quiet")
        self.assertEqual(self.le("add", "quiet", "--path", str(ext)), 0, self.last_error)
        self.assertEqual(self.recorder.calls, [], "add doesn't build")
        self.assertIsNone(lockfile.load(self.project))
        self.assertEqual(self.le("remove", "quiet"), 0, self.last_error)
        self.assertEqual(self.recorder.calls, [], "nor does remove")
        self.assertEqual(self.le("add", "quiet", "--path", str(self.root / "nowhere")), 1, "a path without a manifest fails at once")
        self.assertNotIn("quiet", (self.project / "le_project.toml").read_text())

    def test_startup_and_staleness(self):
        ext = helpers.write_script_extension(self.root / "ext", "ext", "Ext")
        (self.project / "init.tcl").write_text("puts hi\n")
        text = (self.project / projectfile.PROJECT_FILE).read_text().replace('# startup = "init.tcl"', 'startup = "init.tcl"')
        (self.project / projectfile.PROJECT_FILE).write_text(text)
        self.assertEqual(self.add("ext", "--path", str(ext)), 0, self.last_error)
        self.assertEqual(self.recorder.calls[-1]["startup"], (self.project / "init.tcl").resolve())
        self.assertTrue(installer.is_current(self.project))
        # Editing a path extension makes the install stale.
        os.utime(ext / "tcl" / "ext.tcl", (1e10, 1e10))
        self.assertFalse(installer.is_current(self.project))

    def test_install_names_the_layout_engine_it_resolved(self):
        schema = self.layout_engine / "src" / "database" / "schema.py"
        schema.parent.mkdir(parents=True)
        schema.write_text('schema = Schema(\n    name="layout_engine",\n    version="0.50.0",\n)\n')
        self.assertEqual(self.le("install"), 0, self.last_error)
        self.assertIn(f"le: layout_engine 0.2.0 (schema 0.50.0) from path:{self.layout_engine.resolve()}", self.last_output)
        self.assertNotIn("warning", self.last_error)

    def give_layout_engine_the_agents_guide(self) -> Path:
        sources = self.layout_engine / "examples" / "templates"
        sources.mkdir(parents=True)
        for name in ("AGENTS.md.in", "CLAUDE.md.in"):
            (sources / name).write_text((REPO / "examples" / "templates" / name).read_text())
        return sources

    def test_install_keeps_path_extensions_agents_guides_at_the_projects_version(self):
        sources = self.give_layout_engine_the_agents_guide()
        local = helpers.write_script_extension(self.root / "local", "local", "Local")
        agents.refresh(local, sources, "local", "Local", "0.1.0", create=True)
        with open(local / "AGENTS.md", "a") as f:
            f.write("Local notes.\n")
        bare = helpers.write_script_extension(self.root / "bare", "bare", "Bare")
        self.trust_acme()
        work = self.root / "work" / "base"  # published with an AGENTS.md of its own
        work.mkdir(parents=True)
        helpers.run("git", "init", "-q", cwd=work)
        agents.refresh(work, sources, "base", "Base", "0.1.0", create=True)
        self.publish_extension("base", "Base", key=self.acme_key)
        self.assertEqual(self.le("add", "base", "--github", "acme/base", "--tag", "v1.0.0", "--publisher", "acme"), 0, self.last_error)
        self.assertEqual(self.le("add", "bare", "--path", str(bare)), 0, self.last_error)
        self.assertEqual(self.add("local", "--path", str(local)), 0, self.last_error)

        self.assertEqual(agents.section_version(local), "0.2.0")
        self.assertTrue((local / "AGENTS.md").read_text().endswith("Local notes.\n"))
        self.assertIn("le: local: updated AGENTS.md's SDK guide for Layout Engine 0.2.0", self.last_output)
        self.assertEqual(agents.section_version(self.project / ".le" / "src" / "base"), "0.1.0", "a fetched copy is its author's")
        self.assertFalse((bare / "AGENTS.md").exists(), "install doesn't add one")
        self.assertEqual(self.le("install"), 0, self.last_error)
        self.assertNotIn("AGENTS.md", self.last_output, "a current guide isn't rewritten")

        (local / "AGENTS.md").write_text("# Notes only\n")
        self.assertEqual(self.le("install"), 0, self.last_error)
        self.assertIn("local: AGENTS.md has no intact le:sdk section", self.last_error)
        self.assertEqual((local / "AGENTS.md").read_text(), "# Notes only\n")

    def test_a_layout_engine_without_the_guide_leaves_agents_md_alone(self):
        local = helpers.write_script_extension(self.root / "local", "local", "Local")
        agents.refresh(local, REPO / "examples" / "templates", "local", "Local", "0.1.0", create=True)
        self.assertEqual(self.add("local", "--path", str(local)), 0, self.last_error)
        self.assertEqual(agents.section_version(local), "0.1.0")
        self.assertNotIn("AGENTS.md", self.last_output + self.last_error)

    def test_a_passed_over_checkout_in_the_project_is_warned_about(self):
        # A layout_engine/ directory in the project, but the path points at the sibling checkout.
        helpers.fake_layout_engine(self.project / "layout_engine", version="0.3.0")
        self.assertEqual(self.le("install"), 0, self.last_error)
        self.assertIn("not the checkout at layout_engine (a directory in the project)", self.last_error)
        self.use_layout_engine("layout_engine")
        self.assertEqual(self.le("install"), 0, self.last_error)
        self.assertNotIn("warning", self.last_error)
        self.assertIn("le: layout_engine 0.3.0 from path:", self.last_output)

    def test_a_passed_over_submodule_is_warned_about(self):
        helpers.fake_layout_engine(self.project / "deps" / "le", version="0.3.0")
        (self.project / ".gitmodules").write_text(
            '[submodule "deps/le"]\n\tpath = deps/le\n\turl = git@github.com:SynthoSilicon/layout_engine.git\n'
            '[submodule "other"]\n\tpath = other\n\turl = https://github.com/acme/other\n'
        )
        self.assertEqual(self.le("install"), 0, self.last_error)
        self.assertIn(f"not the checkout at {Path('deps/le')} (a git submodule)", self.last_error)
        self.assertNotIn("other", self.last_error)
        self.use_layout_engine("deps/le")
        self.assertEqual(self.le("install"), 0, self.last_error)
        self.assertNotIn("warning", self.last_error)

    def test_the_first_source_build_checks_prerequisites_first(self):
        self.doctor_passes = False
        self.assertEqual(self.le("install"), 1)
        self.assertIn("missing what building Layout Engine from source needs", self.last_error)
        self.assertIn("apt install swig", self.last_error)
        self.assertEqual(self.recorder.calls, [], "nothing is built")
        self.doctor_passes = True
        self.assertEqual(self.le("install"), 0, self.last_error)
        self.assertEqual(self.doctor_calls[-1], (True, []))
        # Once configured, a rebuild doesn't check again.
        (self.project / ".le" / "build").mkdir(parents=True)
        (self.project / ".le" / "build" / "CMakeCache.txt").write_text("")
        calls = len(self.doctor_calls)
        self.assertEqual(self.le("update"), 0, self.last_error)
        self.assertEqual(len(self.doctor_calls), calls)

    def test_le_toolchain_turns_it_on_and_builds_with_it(self):
        made = []
        fake = toolchains.Toolchain(root=self.root / "tc", pixi=self.root / "pixi", key="abc")
        with mock.patch.object(toolchains, "ensure", lambda source: made.append(source) or fake):
            self.assertEqual(self.le("toolchain"), 0, self.last_error)
        self.assertIn("toolchain = true", (self.project / projectfile.PROJECT_FILE).read_text())
        self.assertTrue(projectfile.load(self.project).toolchain)
        self.assertEqual(made, [self.layout_engine.resolve()])
        self.assertIs(self.recorder.calls[-1]["toolchain"], fake)
        self.assertEqual(self.doctor_calls, [], "the toolchain brings what a source build needs")
        self.assertEqual(self.le("doctor"), 0, self.last_error)
        self.assertEqual(self.doctor_calls[-1], (True, []))
        self.assertTrue(self.doctor_toolchain[-1])

        self.assertEqual(self.le("toolchain", "--off"), 0, self.last_error)
        self.assertFalse(projectfile.load(self.project).toolchain)
        self.assertEqual(self.le("install"), 0, self.last_error)
        self.assertIsNone(self.recorder.calls[-1]["toolchain"])

    def test_a_toolchain_that_cant_be_made_stops_the_install(self):
        def fail(source):
            raise toolchains.ToolchainError("this machine has no CA certificates")
        with mock.patch.object(toolchains, "ensure", fail):
            self.assertEqual(self.le("toolchain"), 1)
        self.assertIn("no CA certificates", self.last_error)
        self.assertEqual(self.recorder.calls, [])

    def test_doctor_checks_what_the_project_needs(self):
        self.assertEqual(installer.needs_source_build(self.project), (True, "Layout Engine comes from a local checkout"))
        self.assertEqual(self.le("doctor"), 0, self.last_error)
        self.assertEqual(self.doctor_calls[-1][0], True)
        self.doctor_passes = False
        self.assertEqual(self.le("doctor"), 1)

    def test_whether_a_release_project_needs_a_source_build(self):
        text = (self.project / projectfile.PROJECT_FILE).read_text()
        text = text.replace('path = "../layout_engine"', 'github = "SynthoSilicon/layout_engine"\nversion = ">=0.2, <0.3"')
        (self.project / projectfile.PROJECT_FILE).write_text(text)
        self.assertFalse(installer.needs_source_build(self.project)[0])
        script = helpers.write_script_extension(self.root / "script", "script", "Script")
        self.assertEqual(self.le("add", "script", "--path", str(script)), 0, self.last_error)
        self.assertFalse(installer.needs_source_build(self.project)[0])
        compiled = helpers.write_script_extension(self.root / "compiled", "compiled", "Compiled", extra_contents='cmake = "le_extension.cmake"')
        (compiled / "le_extension.cmake").write_text("")
        self.assertEqual(self.le("add", "compiled", "--path", str(compiled)), 0, self.last_error)
        self.assertEqual(installer.needs_source_build(self.project), (True, "compiled is a compiled extension"))
        self.assertEqual(self.le("remove", "compiled"), 0, self.last_error)
        self.trust_acme()
        self.assertEqual(self.le("add", "remote", "--github", "acme/remote", "--tag", "v1.0.0", "--publisher", "acme"), 0, self.last_error)
        self.assertEqual(installer.needs_source_build(self.project), (True, "remote isn't installed yet, so it may be compiled"))

    def test_an_invalid_edit_is_rolled_back(self):
        before = (self.project / projectfile.PROJECT_FILE).read_text()
        self.assertEqual(self.le("add", "x", "--github", "acme/x", "--tag", "v1", "--publisher", "nobody"), 1)
        self.assertIn("no keys in [trust]", self.last_error)
        self.assertEqual((self.project / projectfile.PROJECT_FILE).read_text(), before)


if __name__ == "__main__":
    unittest.main()
