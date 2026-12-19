from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from threading import Barrier, Lock
from contextlib import redirect_stdout, redirect_stderr
from io import StringIO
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
        result = subprocess.CompletedProcess([], 0, b"Build succeeded", b"")
        with patch.object(run, "execute", return_value=result):
            with self.assertRaises(run.TestError):
                run.run_case(Path("compiler"), case, self.root, 1)
            generation = self.root / ".build/debug/program/.generations/artifact-test"
            generation.mkdir(parents=True, exist_ok=True)
            (generation / ("program.exe" if sys.platform == "win32" else "program")).touch()
            run.run_case(Path("compiler"), case, self.root, 1)

    def test_rejection_requires_expected_diagnostic(self):
        case = ("test", self.source, "reject", "CAT1006")
        good = subprocess.CompletedProcess([], 0, b"Build failed\nmain.cb(1,1): error CAT1006: concept constraints not satisfied", b"")
        for item in (subprocess.CompletedProcess([], 2, good.stdout, b""),
                     subprocess.CompletedProcess([], 0, b"Build failed\nerror CAT1001: syntax", b""),
                     subprocess.CompletedProcess([], 0, b"Build failed", b"")):
            with self.subTest(item=item), patch.object(run, "execute", return_value=item), self.assertRaises(run.TestError):
                run.run_case(Path("compiler"), case, self.root, 1)
        with patch.object(run, "execute", return_value=good):
            run.run_case(Path("compiler"), case, self.root, 1)
            run.run_case(Path("compiler"), ("test", self.source, "reject",
                {"code": "CAT1006", "message": "concept constraints not satisfied"}), self.root, 1)
            with self.assertRaises(run.TestError):
                run.run_case(Path("compiler"), ("test", self.source, "reject",
                    {"code": "CAT1006", "message": "unrelated error"}), self.root, 1)

    def test_stdlib_rejection_preserves_test_kind(self):
        self.source.write_text('include <std>;\n', encoding='utf-8')
        case = ("test", self.source, "reject", "CAT1009")
        result = subprocess.CompletedProcess([], 0, b"Build failed\nerror CAT1009: constraints", b"")
        with patch.object(run, "execute", return_value=result) as execute:
            run.run_case(Path("compiler"), case, self.root, 1)
            self.assertEqual(execute.call_args.args[3], b"check program\nexit\n")

    def test_project_library_contracts(self):
        for source, expected in (("include <clib>;", {"clib"}),
                                 ("include <std>;", {"std", "clib"} | ({"windows"} if run.os.name == "nt" else set())),
                                 ("include <amalgam>;", {"amalgam", "std", "clib"} | ({"windows"} if run.os.name == "nt" else set()))):
            with self.subTest(source=source):
                self.source.write_text(source, encoding="utf-8")
                result = subprocess.CompletedProcess([], 0, b"Build failed\nerror CAT1009: constraints", b"")
                with patch.object(run, "execute", return_value=result):
                    run.run_case(Path("compiler"), ("test", self.source, "reject", "CAT1009"), self.root, 1)
                manifest = (self.root / "cinnabar.yaml").read_text(encoding="utf-8")
                targets = manifest.split("\ntargets:\n", 1)[1]
                for name in ("clib", "std", "windows", "amalgam"):
                    self.assertEqual(f"  {name}:\n" in targets, name in expected)
                self.assertIn("  clib:\n    type: interface\n", manifest)

    def test_manifest_semantic_platform_types(self):
        result = subprocess.CompletedProcess([], 0, b"Build failed\nerror CAT1009: constraints", b"")
        with patch.object(run, "execute", return_value=result):
            run.run_case(Path("compiler"), ("test", self.source, "reject", "CAT1009"), self.root, 1)
        manifest = (self.root / "cinnabar.yaml").read_text(encoding="utf-8")
        platforms = manifest.split("\nplatforms:\n", 1)[1].split("\ntargets:\n", 1)[0]
        self.assertIn("  host:\n    triple: host\n    inherit-target-types: true", platforms)
        self.assertIn("  windows:\n    triple: x86_64-pc-windows-msvc\n    types:\n      - std::platform::Windows", platforms)
        self.assertIn("  linux:\n    triple: x86_64-unknown-linux-gnu\n    types:\n      - std::platform::Linux", platforms)

    def test_dependency_failure_cannot_satisfy_rejection(self):
        result = subprocess.CompletedProcess([], 0, b"Build failed\nerror CAT1009: dependency\n[startup] Opening default target program\nBuild failed", b"")
        with patch.object(run, "execute", return_value=result), self.assertRaisesRegex(run.TestError, "library startup failed"):
            run.run_case(Path("compiler"), ("test", self.source, "reject", "CAT1009"), self.root, 1)

    def test_run_checks_exit_and_output(self):
        case = ("test", self.source, "run", {"exit": 42, "stdout": "hello\n"})
        def execute(command, cwd, timeout, commands=None):
            if len(command) > 1:
                generation = cwd / ".build/debug/program/.generations/artifact-test"
                generation.mkdir(parents=True, exist_ok=True)
                (generation / ("program.exe" if sys.platform == "win32" else "program")).touch()
                return subprocess.CompletedProcess(command, 0, b"Build succeeded", b"")
            return subprocess.CompletedProcess(command, 42, b"hello\n", b"")
        with patch.object(run, "execute", side_effect=execute):
            run.run_case(Path("compiler"), case, self.root, 1)
        case = ("test", self.source, "run", {"exit": 42, "stdout": "wrong"})
        with patch.object(run, "execute", side_effect=execute), self.assertRaises(run.TestError):
            run.run_case(Path("compiler"), case, self.root, 1)

    def test_parallel_workers_isolate_work_and_report_failures(self):
        barrier = Barrier(2, timeout=5)
        lock = Lock()
        seen = set()
        cases = [(name, self.source, "compile", True) for name in ("a", "b")]
        def fake(compiler, case, work, timeout):
            self.assertTrue(work.is_dir())
            with lock:
                self.assertNotIn(work, seen)
                seen.add(work)
            barrier.wait()
            if case[0] == "b":
                raise run.TestError("expected failure")
        stdout, stderr = StringIO(), StringIO()
        with patch.object(run, "run_case", side_effect=fake), redirect_stdout(stdout), redirect_stderr(stderr):
            self.assertEqual(run.run_cases(Path("compiler"), cases, self.root, 1, 2), 1)
        self.assertEqual(len(seen), 2)
        self.assertIn("PASS a", stdout.getvalue())
        self.assertIn("FAIL b: expected failure", stderr.getvalue())

    def test_serial_worker_mode(self):
        cases = [(name, self.source, "compile", True) for name in ("a", "b")]
        with patch.object(run, "run_case") as fake, redirect_stdout(StringIO()):
            self.assertEqual(run.run_cases(Path("compiler"), cases, self.root, 1, 1), 0)
        self.assertEqual([call.args[1][0] for call in fake.call_args_list], ["a", "b"])

    def test_real_process_timeout_and_missing_executable(self):
        with self.assertRaises(run.TestError):
            run.execute([sys.executable, "-c", "import time; time.sleep(2)"], self.root, 0.1)
        with self.assertRaises(run.TestError):
            run.execute([str(self.root / "missing")], self.root, 1)


if __name__ == "__main__":
    unittest.main()
