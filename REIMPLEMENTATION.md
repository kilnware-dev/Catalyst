# Catalyst reimplementation plan

## First checkpoint: declarations and build structure

Create the compiler's initial headers, create the corresponding `.cpp` files, and register every source explicitly in CMake. This checkpoint defines the structure and interfaces only. The user reviews the design directly.

Use the current `src/` directory for the C++ compiler. Keep semantic analysis inside `frontend/` and IR inside `intermediate/`.

### Files

```text
src/
  main.cpp
  compiler.hpp
  compiler.cpp
  driver/
    command_line.hpp
    command_line.cpp
  core/
    diagnostic.hpp
    diagnostic.cpp
  frontend/
    source.hpp
    source.cpp
    token.hpp
    lexer.hpp
    lexer.cpp
    ast.hpp
    ast.cpp
    parser.hpp
    parser.cpp
    semantic/
      types.hpp
      types.cpp
      program.hpp
      program.cpp
      analyzer.hpp
      analyzer.cpp
  intermediate/
    ir.hpp
    ir.cpp
    lowering.hpp
    lowering.cpp
    verifier.hpp
    verifier.cpp
  backend/
    llvm/
      backend.hpp
      backend.cpp
```

Keep `token.hpp` header-only because it initially contains data declarations. The other `.cpp` files initially contain only their matching header include. `main.cpp` contains no function definition at this checkpoint.

### Implementation style

- Write an ordinary lexer with explicit character handling and a keyword table.
- Write an ordinary recursive-descent parser with explicit functions for declarations, statements, types, and expressions. Use a fixed operator precedence table for expression parsing.
- Use concrete structs, enum classes, vectors, and maps. Standard library containers are fine. Do not introduce custom template frameworks, compile-time grammar descriptions, CRTP, macro-generated node registries, or generic visitor systems.
- Represent different syntax forms with explicitly declared payload structs and a direct tagged representation, such as a concrete `std::variant`. Dispatch with ordinary switches and explicit case handling. Choose and document one representation before declaring the AST.
- Use a small set of explicit IDs for sources, syntax nodes, declarations, types, and IR entities. Give different ID kinds distinct concrete types when they can be confused. Do not rebuild a generic ID template framework.
- Implement each language rule in its owning phase. Equivalent constructs must use the same semantic checks. Direct code is not permission to recognize individual test programs or patch errors in a later phase.
- Cinnabar template support is a later language feature. It does not require the C++ implementation to use a template-based compiler framework.

### Header responsibilities

| Header | Declarations to establish |
| --- | --- |
| `core/diagnostic.hpp` | Severity, diagnostic code, diagnostic record, diagnostic collection, and rendering entry points. |
| `frontend/source.hpp` | Source ID, byte span, owned source contents, and source collection. |
| `frontend/token.hpp` | Token kind, source span, and token buffer. |
| `frontend/lexer.hpp` | Lexing input and result, and lexer entry point. |
| `frontend/ast.hpp` | Explicit syntax node kinds and payloads, syntax type expressions, node IDs, and AST ownership. |
| `frontend/parser.hpp` | Parser input and result, and parser entry point. Keep individual parsing routines private. |
| `frontend/semantic/types.hpp` | Semantic type kinds, concrete type records, type IDs, and the type table. |
| `frontend/semantic/program.hpp` | Declaration records, symbol and scope records, resolved references, and checked expression facts. |
| `frontend/semantic/analyzer.hpp` | Semantic analysis input and result, and analysis entry point. |
| `intermediate/ir.hpp` | Concrete function, block, instruction, operand, and terminator records with semantic types. |
| `intermediate/lowering.hpp` | Checked-program-to-IR lowering input and result, and entry point. |
| `intermediate/verifier.hpp` | IR verification result and entry point. |
| `backend/llvm/backend.hpp` | Verified-IR code generation and linking requests and results. LLVM types remain private to implementation files. |
| `compiler.hpp` | Compilation options, result, and orchestration entry point. |
| `driver/command_line.hpp` | Command-line entry point. |

Define the records needed by those interfaces, with explicit ownership and failure states. Avoid declaring dozens of future operations or reserving placeholder fields for unimplemented language features. Concrete public layouts need user review before the scaffold is written.

Diagnostics use source spans shared by the phases. Put the small source-ID/span declarations in `frontend/source.hpp` without making it depend on diagnostics; `core/diagnostic.hpp` can include that header. This avoids an include cycle.

### Data flow and invariants

```text
source text -> tokens -> syntax AST -> checked program -> IR -> verified IR -> machine code
```

- The source collection owns file contents for the entire compilation. Tokens and diagnostics identify ranges by source ID and byte offsets.
- The AST owns syntax. Parsing does not resolve names or assign semantic types.
- Semantic analysis owns symbol resolution and type checking. It records facts using syntax and declaration IDs without rewriting syntax into code-generation nodes.
- The type table supplies a shared identity for equivalent semantic types. Written type syntax and resolved semantic types are separate representations.
- IR contains resolved entities and concrete types. Lowering requires successful semantic analysis.
- The verifier checks the IR contract before code generation. The backend receives IR and its required type information; it does not inspect AST bodies or perform language lookup.
- The compilation entry point owns phase results and stops after a failed phase. The driver parses arguments and reports results.
- IDs remain valid when storage grows. Code must not keep vector element pointers or references across operations that can reallocate storage.

### CMake work at the first checkpoint

1. Replace the stale `bootstrap/...` source paths with explicit paths to the files listed above. Leave `old/` outside the active build.
2. Initially create a `catalyst_core` object-library target for all compiler `.cpp` files except `main.cpp`, plus a `catalyst_entry` object-library target containing `main.cpp`. List the headers on the appropriate target for IDE visibility.
3. Give both targets the `src/` include directory and C++23 settings. Each `.cpp` includes its matching header, so building the objects checks those declarations.
4. Defer LLVM, LLD, and CLI11 package requirements and links until implementations actually use them. The declaration scaffold must not need external packages merely to compile its headers. The existing vcpkg preset can remain; do not make toolchain setup part of compiler initialization.
5. Once the driver and real `main` exist in a later checkpoint, change the core to a static library and replace the entry object target with the `Catalyst` executable linked to that library. Add backend dependencies when backend implementation begins.

The first checkpoint deliberately builds objects, not a linked executable: supplying a fake `main` or stub function bodies would violate the declarations-only scope.

### First-checkpoint acceptance criteria

- Every listed header exists, has an include guard or `#pragma once`, and declares its agreed data and interfaces.
- Every listed `.cpp` exists and is explicitly included in CMake.
- There are no function bodies, inline implementations, fake success returns, throwing stubs, lexer/parser logic, semantic analysis, IR transformations, or code generation.
- The object targets compile. This establishes that the declarations are syntactically valid; it does not establish a working compiler.
- The Python suite and Cinnabar cases stay available for later implementation. They are expected to fail until an executable compiler exists.

## Later implementation checkpoints

These are the implementation order after the first checkpoint is reviewed. They are not work to perform during scaffolding.

1. **Sources and diagnostics:** file ownership, spans, source loading, error records, and text/JSON rendering. Establish stable diagnostic codes and process exit meanings.
2. **Lexer:** identifiers, keywords, punctuation, integer tokens, comments, and source locations. Keep literal token recognition separate from semantic literal typing.
3. **Parser:** functions, parameters, blocks, returns, local declarations, calls, parentheses, and aliases. Add malformed-input recovery after the basic parser reports precise errors.
4. **Semantic analysis:** declaration collection, lexical scopes, type resolution, calls, local initialization, return checking, and inferred locals. Resolve the tests' documented language assumptions with the user before fixing their expected behavior as normative.
5. **IR and lowering:** represent checked functions, parameters, locals, calls, returns, and control flow. Lower through one shared path and verify it before introducing LLVM output.
6. **LLVM backend:** emit and link the small checked language subset. Make literal-return programs run first, then locals, calls, and aliases.
7. **Driver and integration:** finish the runner-compatible interface, `COMPILER SOURCE -o OUTPUT`, with `--diagnostics=json` for rejection tests. Run the existing 25 cases and hello-world compatibility case as supported; report failures without weakening their expectations.
8. **Broader language support:** add operators, branches, loops, source registration/imports, classes, lifetimes, and Cinnabar templates in separately reviewed increments. Add concrete representations only when a feature needs them.

At each implementation checkpoint, use the specification and small failing cases to establish the rule, implement that rule in its owning phase, run relevant checks, and commit the focused result. Do not copy the archived architecture wholesale. C interoperability and the hello-world link requirements need their own explicit support before that case can pass.
