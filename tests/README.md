# Cinnabar executable tests

Install Python 3.11 or newer, build the compiler, and run from the repository root:

```powershell
python tests/run.py --compiler path/to/Catalyst.exe
python tests/run.py --compiler path/to/Catalyst.exe --test hello_world
python tests/run.py --compiler path/to/Catalyst.exe --suite . --timeout 60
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

The runner's compiler interface is `COMPILER SOURCE -o OUTPUT`. Rejection tests also pass `--diagnostics=json` and expect one JSON object on stdout with a `diagnostics` array whose entries contain `severity` and `code` strings. These are requirements for a compatible compiler, based on the archived compiler interface; the new compiler has not implemented them yet. Diagnostic code stability must be decided before relying on specific rejection cases.

The 25 cases under `simple/`, the template and import cases, and the existing hello-world case are provisional Catalyst regression tests, not yet a normative Cinnabar conformance suite. The current specification leaves integer-literal type selection, executable entry-point behavior, and function-parameter scope open. Rejection codes are compatibility expectations taken from the archived compiler; the fresh compiler must adopt a stable diagnostic contract before these are portable across implementations. The hello-world case also uses C interoperability, which remains open in the specification. See [simple-test-plan.md](simple-test-plan.md) for the simple cases and [template-import-test-plan.md](template-import-test-plan.md) for template and source visibility coverage.
