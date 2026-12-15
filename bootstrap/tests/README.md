# Cinnabar executable tests

Install Python 3.11 or newer, build the compiler, and run from the repository root:

```powershell
python tests/run.py --compiler path/to/Crucible.exe
python tests/run.py --compiler path/to/Crucible.exe --test hello_world
python tests/run.py --compiler path/to/Crucible.exe --suite . --timeout 60
python -m unittest discover -s tests -p test_runner.py
```

The runner discovers `suite.toml` files recursively. Test IDs consist of the suite directory relative to `tests/`, followed by the table name. `--suite` selects an exact suite directory (`.` selects the root suite); `--test` selects an exact ID. An empty selection is an error. Each test gets a fresh temporary working directory, including when runners execute concurrently. Files are removed after the run. The timeout applies separately to compilation and execution.

```toml
[return_value]
source = "simple/return_value/main.cb"
run = { exit = 42 }

[valid]
source = "simple/valid/main.cb"
compile = true

[invalid]
source = "simple/invalid/main.cb"
reject = "CAT1000"
```

`source` is relative to the suite directory and must point to a file within it. Each test specifies exactly one outcome. `compile` requires a successful compiler exit and an executable output. `run` additionally checks the exit code (0–255) and optionally `stdout` and `stderr` as exact UTF-8 bytes, including newlines. Unspecified streams are not checked. `reject` requires exit status 1 and an error with the requested diagnostic code; a crash, malformed output, or unrelated error fails. The suite validates every manifest before running tests.

The runner creates a separate `cinnabar.yaml` in each temporary working directory and starts `COMPILER MANIFEST`. It submits `build program` for positive cases or `check program` for rejection cases, then exits the live shell. Native outputs must appear in `.build/debug/program/`. Rejections require a ready diagnostic-error status and the expected structured diagnostic code. Diagnostic code stability remains a compatibility concern.

The 25 cases under `simple/`, the template and import cases, and the existing hello-world case are provisional Crucible regression tests, not yet a normative Cinnabar conformance suite. The current specification leaves integer-literal type selection, executable entry-point behavior, and function-parameter scope open. Rejection codes are compatibility expectations taken from the archived compiler; the fresh compiler must adopt a stable diagnostic contract before these are portable across implementations. The hello-world case also uses C interoperability, which remains open in the specification. See [simple-test-plan.md](simple-test-plan.md) for the simple cases and [template-import-test-plan.md](template-import-test-plan.md) for template and source visibility coverage.
