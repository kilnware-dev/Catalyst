# Catalyst Compiler Handoff

## Current state

The worktree contains the in-progress compiler architecture work requested in this thread. The function-instance/monomorphic IR pipeline is substantially implemented: semantic instances are represented in IR, source bodies lower to CFG, the verifier checks function bodies, and LLVM lowering consumes IR bodies. The old AST-body LLVM lowering was removed. Do not treat this as complete until the remaining compiler issues below are fixed and the pipeline is exercised end to end.

Recent focused fixes add source spans to `TypeSyntax` and use the written type name and span for visibility diagnostics. A missing-type diagnostic now underlines `std::allocation_failure` or `std::overflow` rather than the enclosing function/operator name. The grammar for qualified concept function requirements was extended to admit templated owner components.

## Build and observed validation

Build only the compiler target, not a generated `Catalyst.exe`:

```powershell
cmd.exe /d /c 'call "C:\Program Files\Microsoft Visual Studio\18\Community\Common7\Tools\VsDevCmd.bat" -arch=amd64 -host_arch=amd64 && ninja -C .build\debug bootstrap'
```

This command completed successfully after the latest edits. The existing hello example also completed semantic analysis, IR verification, LLVM generation, and LLVM module verification:

```powershell
.\.build\debug\bootstrap.exe examples\hello.cb --emit llvm-ir --output NUL
```

The current compiler does **not** yet compile the checked-in std source graph or `examples/module_import.cb`. `src/main.cb` fails during source registration/parsing and visibility validation. No tests or per-check executables were added.

## Next work

1. Make top-level source directives parse through the shared grammar and AST path. `examples/module_import.cb` reports `Expected a declaration at file scope` on `import <std::vector>;`; the grammar production currently does not accept qualified module identifiers although the AST parser does.
2. Resolve no-semicolon imports in current sources. `src/std/string.cb` and `src/frontend/token.cb` contain `import <...>` without `;`, while Cinnabar §03 currently requires semicolons. Do not silently relax only Catalyst. Decide the intended language change: if these spellings must remain, update the shared Cinnabar grammar/spec and Catalyst uniformly; otherwise add the required semicolons to those source files. The design reviewer rejected a Catalyst-only relaxation.
3. Fix inline concept function requirements. The current `src/std/string.cb` line using `requires concept { fn obj_t::to_string(...) -> ...; }` still causes parse recovery at the requirement semicolon and later `obj_t`/type visibility cascades. Ensure the inline concept parser, grammar matcher, and semantic constraint evaluation all agree; preserve templated owner resolution and return alternatives.
4. Re-run `bootstrap` against `src/main.cb`, `examples/module_import.cb`, and existing relevant examples using `--emit llvm-ir --output NUL`. Do not build the user program `Catalyst.exe`, add tests, or create individual test executables.
5. Continue the whole-program template/ordinary-function pipeline audit. Check canonical instance identity sharing, per-instance substitutions/facts, IR verifier coverage, LLVM's lack of AST-body access, and any remaining class-template AST cloning. Resolve discovered failures rather than stopping at an intermediate successful build.

## Architectural notes

- Keep one generic `FunctionInstance` model for ordinary functions and specializations.
- Keep semantic facts keyed by instance/substitution identity; lower each concrete instance to monomorphic CFG IR.
- LLVM must consume verified IR bodies and must not regain AST-body fallbacks.
- Slice indexing now uses a slice SSA value as a place root. The root is valid only for a slice-index projection; verifier and backend changes are part of the uncommitted IR work and need continued validation.
- Source discovery was changed to parse directives first and use AST directive records, avoiding raw scans that mistake tokens inside function bodies for file registrations.
- The independent design reviewer approved carrying each type occurrence's own span through visibility checks and recommended resolving namespace lookup centrally only after reproducing a genuine lookup defect. Do not add a builtin- or type-associated-owner visibility special case.

## Worktree cautions

The initial worktree already contained broad uncommitted user changes. This requested checkpoint includes those workspace changes, but generated native files `examples/hello` and `examples/module_import` are intentionally excluded. They are generated binaries, not source. Preserve that distinction in future staging.
