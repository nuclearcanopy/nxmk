"""Smoke-test nxmk's Bash build wrapper with a recording CMake shim."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class BuildWrapperTest(unittest.TestCase):
    def setUp(self):
        workspace = tempfile.TemporaryDirectory(prefix="nxmk wrappers ")
        self.addCleanup(workspace.cleanup)
        self.root = Path(workspace.name)
        shutil.copy(ROOT / "build_all.sh", self.root)
        shim_dir = self.root / "bin"
        shim_dir.mkdir()
        shim = shim_dir / "cmake"
        shim.write_text(
            "#!/usr/bin/env python3\n"
            "import json, os, sys\n"
            "args = sys.argv[1:]\n"
            "with open(os.environ['CMAKE_TEST_LOG'], 'a') as f:\n"
            "    f.write(json.dumps(args) + '\\n')\n"
            "phase = 'build' if args[0] == '--build' else 'configure'\n"
            "sys.exit(23 if phase == os.environ.get('CMAKE_TEST_FAIL') else 0)\n"
        )
        shim.chmod(0o755)
        self.log = self.root / "cmake.jsonl"
        self.env = dict(os.environ, PATH=f"{shim_dir}{os.pathsep}{os.environ['PATH']}", CMAKE_TEST_LOG=str(self.log))

    def invoke(self, *args, fail=""):
        self.log.write_text("")
        result = subprocess.run(
            ["bash", str(self.root / "build_all.sh"), *args], cwd=self.root,
            env=dict(self.env, CMAKE_TEST_FAIL=fail), capture_output=True, text=True, timeout=30,
        )
        return result, [json.loads(line) for line in self.log.read_text().splitlines()]

    def test_arguments_survive_and_both_names_build_hhkb_pro(self):
        for name in ("hhkb", "hhkb_pro"):
            with self.subTest(name=name):
                result, calls = self.invoke("-b", name, "-d", "HHKB_HYBRID", "-m", "one;two")
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                configure, build = calls
                for flag in ("-DKEYBOARD=hhkb_pro", "-DMCU=stm32l072", "-DDMK_MODULES=one;two",
                             f"-DKEYBOARD_DIR={self.root}/keyboards/hhkb_pro"):
                    self.assertIn(flag, configure)
                define = next(a for a in configure if a.startswith("-DDEFINE="))
                self.assertIn("HHKB_HYBRID", define)
                self.assertIn("HHKB_RT_KEYMASK=1", define)
                self.assertEqual(build[:2], ["--build", str(self.root / "build/hhkb-script")])

    def test_cmake_failures_propagate(self):
        for phase, count in (("configure", 1), ("build", 2)):
            with self.subTest(phase=phase):
                result, calls = self.invoke("-d", "HHKB_HYBRID", fail=phase)
                self.assertEqual(result.returncode, 23, result.stdout + result.stderr)
                self.assertEqual(len(calls), count)

    def test_other_keyboards_are_rejected(self):
        result, calls = self.invoke("-b", "corne")
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(calls, [])


if __name__ == "__main__":
    unittest.main()
