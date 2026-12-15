import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

import run


class RunnerTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        (self.root / "main.cb").write_text("source", encoding="utf-8")
        self.source = self.root / "main.cb"

    def test_manifest_validation_and_discovery(self):
        (self.root / "suite.toml").write_text('[example]\nsource = "main.cb"\nrun = { exit = 42 }\n', encoding="utf-8")
        self.assertEqual(run.load_suites(self.root)[0][0], "example")
        (self.root / "suite.toml").write_text('[example]\nsource = "../missing.cb"\ncompile = true\n', encoding="utf-8")
        with self.assertRaises(run.TestError):
            run.load_suites(self.root)
        (self.root / "suite.toml").write_text('[example]\nsource = "main.cb"\ncompile = true\nreject = "x"\n', encoding="utf-8")
        with self.assertRaises(run.TestError):
            run.load_suites(self.root)

    def test_compile_requires_output(self):
        case = ("test", self.source, "compile", True)
        result = subprocess.CompletedProcess([], 0, b"state=ready code=0", b"")
        with patch.object(run, "execute", return_value=result):
            with self.assertRaises(run.TestError):
                run.run_case(Path("compiler"), case, self.root, 1)
            (self.root / ".build/debug/program").mkdir(parents=True, exist_ok=True)
            (self.root / ".build/debug/program" / ("program.exe" if sys.platform == "win32" else "program")).touch()
            run.run_case(Path("compiler"), case, self.root, 1)

    def test_rejection_requires_expected_structured_error(self):
        case = ("test", self.source, "reject", "E1")
        def result(code, payload):
            return subprocess.CompletedProcess([], 0 if code == 1 else code, b"state=ready code=1\n" + json.dumps(payload).encode(), b"")
        good = {"diagnostics": [{"severity": "error", "code": "E1"}]}
        for item in (result(2, good), result(1, {"diagnostics": [{"severity": "error", "code": "E2"}]}), result(1, {})):
            with self.subTest(item=item), patch.object(run, "execute", return_value=item), self.assertRaises(run.TestError):
                run.run_case(Path("compiler"), case, self.root, 1)
        with patch.object(run, "execute", return_value=result(1, good)):
            run.run_case(Path("compiler"), case, self.root, 1)

    def test_run_checks_exit_and_output(self):
        case = ("test", self.source, "run", {"exit": 42, "stdout": "hello\n"})
        def execute(command, cwd, timeout, commands=None):
            if len(command) > 1:
                (cwd / ".build/debug/program").mkdir(parents=True, exist_ok=True)
                (cwd / ".build/debug/program" / ("program.exe" if sys.platform == "win32" else "program")).touch()
                return subprocess.CompletedProcess(command, 0, b"state=ready code=0", b"")
            return subprocess.CompletedProcess(command, 42, b"hello\n", b"")
        with patch.object(run, "execute", side_effect=execute):
            run.run_case(Path("compiler"), case, self.root, 1)
        case = ("test", self.source, "run", {"exit": 42, "stdout": "wrong"})
        with patch.object(run, "execute", side_effect=execute), self.assertRaises(run.TestError):
            run.run_case(Path("compiler"), case, self.root, 1)

    def test_real_process_timeout_and_missing_executable(self):
        with self.assertRaises(run.TestError):
            run.execute([sys.executable, "-c", "import time; time.sleep(2)"], self.root, 0.1)
        with self.assertRaises(run.TestError):
            run.execute([str(self.root / "missing")], self.root, 1)


if __name__ == "__main__":
    unittest.main()
