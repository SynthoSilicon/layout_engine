"""The pip wheel: its contents, and `le` run from it once installed into a fresh venv."""

import importlib.util
import os
import shutil
import subprocess
import sys
import tempfile
import tomllib
import unittest
import zipfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / "tools" / "le"))
import build_wheel  # noqa: E402


class WheelTest(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp())
        self.wheel = build_wheel.build(REPO, "9.8.7", self.tmp / "dist")

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def test_wheel_carries_le_its_data_and_entry_point(self):
        with zipfile.ZipFile(self.wheel) as z:
            names = set(z.namelist())
            self.assertIn("le/cli.py", names)
            self.assertIn("le/openssh/pixi.toml", names)
            self.assertIn("le/_codegen/extension_manifest.py", names)
            self.assertIn("le/_data/keys/allowed_signers", names)
            self.assertIn("le/_data/templates/AGENTS.md.in", names)
            self.assertIn("le/_data/templates/tcl/le_extension.toml", names)
            self.assertFalse([n for n in names if "__pycache__" in n or n.endswith(".pyc")])
            self.assertEqual(z.read("le/_data/le_version.txt"), b"9.8.7\n")
            info = "layout_engine_le-9.8.7.dist-info"
            self.assertIn(b"le = le.cli:main", z.read(f"{info}/entry_points.txt"))
            self.assertIn(b"License: Apache-2.0\n", z.read(f"{info}/METADATA"))
            self.assertEqual(z.read(f"{info}/LICENSE"), (REPO / "LICENSE").read_bytes())
            self.assertEqual(z.read(f"{info}/NOTICE"), (REPO / "NOTICE").read_bytes())
            record = z.read(f"{info}/RECORD").decode().splitlines()
            self.assertEqual(len(record), len(names))

    @unittest.skipUnless(importlib.util.find_spec("ensurepip"), "no ensurepip to make a venv with pip")
    def test_installed_le_runs_from_its_own_data(self):
        venv = self.tmp / "venv"
        subprocess.run([sys.executable, "-m", "venv", str(venv)], check=True, capture_output=True)
        pip = subprocess.run([str(venv / "bin" / "python"), "-m", "pip", "install", "--no-index", "-q", str(self.wheel)],
                             capture_output=True, text=True)
        self.assertEqual(pip.returncode, 0, pip.stderr)
        le = str(venv / "bin" / "le")
        # Away from any checkout, so nothing can come from a source tree.
        work = self.tmp / "work"
        work.mkdir()
        env = {k: v for k, v in os.environ.items() if k != "PYTHONPATH"}

        def run(*args):
            result = subprocess.run([le, *args], cwd=work, env=env, capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            return result

        self.assertEqual(run("--version").stdout, "le 9.8.7\n")
        run("new-extension", "my_ext", "--template", "tcl", "--license", "mit", "--copyright", "Acme")
        self.assertIn(" Acme\n", (work / "my_ext" / "LICENSE").read_text())
        manifest = tomllib.loads((work / "my_ext" / "le_extension.toml").read_text())
        self.assertEqual(manifest["extension"]["name"], "my_ext")
        self.assertIn("Layout Engine 9.8.7", (work / "my_ext" / "AGENTS.md").read_text())
        run("init", "chip")
        project = tomllib.loads((work / "chip" / "le_project.toml").read_text())
        self.assertEqual(project["layout_engine"]["version"], ">=9.8, <9.9")


if __name__ == "__main__":
    unittest.main()
