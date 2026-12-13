# Current Cinnabar source/spec issues

Checked against the current source tree and the Cinnabar draft at
`Cinnabar/docs/spec` (2026-12-11). “Open” means the spec has not settled the
construct; it is not being treated as an implementation defect. Findings
outside the current `src/main.cb` registration closure are separated below.

## Registered by `src/main.cb`

### Confirmed source/spec mismatch

- [`src/std/string.cb:177`](../src/std/string.cb#L177) ends the `basic_string`
  class definition with `};`. The spec says a class definition ends at its
  closing brace and has no following semicolon (05, “Type Declarations”). The
  source needs to drop the semicolon, or the spec needs an explicit rule
  permitting it.
- [`src/std/memory.cb:38`](../src/std/memory.cb#L38) deletes `operator=`. The
  declaration grammar permits `= delete` only for the specified copy and move
  constructor form; the operator declaration production ends with `;` or a
  function body (05, “Declarators”). The source needs to change, or the spec
  needs to define deleted assignment operators.

### Source uses syntax or behavior not specified by the current spec

- [`src/std/memory.cb:8,58,66`](../src/std/memory.cb#L8) uses the `nullptr`
  literal. The expression grammar's literal list does not include it (04,
  “Expression Grammar”), and the spec does not define a null-literal spelling
  or its type. Pointer clauses discuss null pointer values, but do not define
  this source construct.
- [`src/std/memory.cb:21`](../src/std/memory.cb#L21) declares
  `op ()(this, ptr_t ptr)`, and
  [`src/std/memory.cb:67`](../src/std/memory.cb#L67) calls a deleter object as
  `this.deleter(ptr)`. The declaration grammar only specifies `fn operator`
  followed by an operator spelling; the spelling is one operator token, and
  callable-object syntax/semantics are not defined (04, “Expression Grammar”;
  05, “Declarators”). `op` and `operator()` are not specified spellings.
- [`src/lexer.cb:1-3`](../src/lexer.cb#L1) and
  [`src/std/clib.cb:4-9`](../src/std/clib.cb#L4) declare `extern "C"` functions;
  [`src/std/clib.cb:5`](../src/std/clib.cb#L5) also uses a variadic `...`
  parameter. The current declaration grammar does not specify C linkage or
  variadic function declarations, and the foreign-interoperability clauses
  leave detailed ABI rules open (03, “Projects and Foreign Frontends”; 05,
  “Declarators”). The source relies on an implementation extension here.

## Spec consistency question

## Compiler implementation gap found in the current source closure

- [`src/std/string.cb:5-7`](../src/std/string.cb#L5) declares a function template with an inline-concept `requires` clause between its template head and `export fn`. The Cinnabar grammar permits a template head followed by a requires clause before a function declarator (05, “Declarators”; 06, “Explicit Constraint Clauses”), and inline concept requirements are valid constraint primaries (06, “Concept Declarations”). The current `FunctionDecl::grammar` prefix does not include `requires`, so `Dispatch::classify` fails before the existing function parser can consume it. This is a compiler parsing gap, not an unspecified source construct.
  The placement of `export` after the template head and requires clause is not fully settled: §03 says exact export-declaration grammar remains open, while its example uses `export fn`. Preserve the source's currently accepted placement as an explicitly open compatibility form; do not claim that ordering is normative or reject it during parser migration.
- The same omission exists in the current class and type-alias selection prefixes. The specification permits requires clauses on class and type-alias declarations (05, “Type Declarations”); `ClassDecl::parse` does not consume one, and `TypeAliasDecl::parse` explicitly reports constrained aliases unsupported. These are implementation gaps, not source/spec mismatches. Resolve them through the reviewed complete grammar-plan cutover rather than a parallel active prefix classifier.

- The import rules say that an import exposes exported declarations, but do not
  state whether a visible declaration's signature also exposes the nominal
  identity of a referenced class whose declaration is not exported. The compiler
  work follows the requested opaque-handle behavior: a visible declaration may
  expose the identity of an actual class declaration through a valid nominal
  `C*`, `C&`, or `C$` type use, including a non-template alias chain resolved at
  each alias's own lookup point. The caller can pass that exact pointer/reference
  form to visible APIs. This does not expose class definitions, members, layout,
  by-value storage, or inheritance. Opaque class-template specializations are
  not exposed until they can use the semantic specialization cache. Specify
  whether signature-based identity exposure is intended and which declaration
  kinds and type compositions it covers.
- The spec has point-aware declaration visibility, but the bootstrap compiler
  still supports only a subset of imported template lookup. Visible imported
  unconstrained, fixed-arity ordinary function templates participate in
  overload resolution and instantiation. A visible imported constrained
  template or template with a signature pattern the matcher cannot represent
  produces an unsupported-feature diagnostic at the call if it could affect
  the selected overload. Unused or hidden function templates do not fail
  compilation through the old cross-file template gate. Concept, operator,
  and global-variable cross-file support remain incomplete.
- [06, concept operation requirements](../../Cinnabar/docs/spec/sections/06-templates.tex#L333)
  says a deleted operation selected as a witness makes the requirement
  unsatisfied. [05, declaration grammar](../../Cinnabar/docs/spec/sections/05-declarations-and-statements.tex#L25)
  only permits deleted copy and move constructors, which are not function or
  operator witnesses. Clarify whether deleted ordinary functions and operators
  should be added to the grammar, or narrow the witness rule to an expressible
  declaration form.
- [`src/std/string.cb:47`](../src/std/string.cb#L47) writes
  `malloc(bytes, alignment) ?? mut void*`. The abbreviated-dispatch grammar
  permits a primitive keyword or type name; a complete pointer type must be
  parenthesized as `?? (mut void*)` (04, “Result Dispatch Expressions,”
  §04:499). The current source spelling is outside the specified grammar.
- [`src/main.cb:16,21,29,34`](../src/main.cb#L16) uses
  `failure.text() ?? std::string`. `text()` declares the ordinary result
  alternatives `string | allocation_failure | overflow`, while `main` returns
  only `i32`. Abbreviated dispatch propagates a nonselected alternative only
  when the enclosing function declares that same alternative (04, “Result
  Dispatch Expressions,” §04:542–545); these uses therefore do not have a
  specified propagation destination.

## Specification ambiguity affecting result dispatch

- [04, §04:509 and example §04:514](../../Cinnabar/docs/spec/sections/04-expressions.tex#L509)
  says an explicit-result compound dispatch automatically initializes its
  result from a normally completed operand, and the example handles only the
  `allocation_failure` branch from `mut void* | allocation_failure`.
  [04, §04:557](../../Cinnabar/docs/spec/sections/04-expressions.tex#L557)
  separately requires every function-result alternative to match a `case` or
  `default`. The text does not define precedence when an alternative can both
  initialize the explicit result and match a handler, how `default` interacts
  with automatic initialization, or how multiple convertible alternatives are
  routed. Do not select an implementation precedence as normative without a
  specification decision; diagnose ambiguous uses until clarified.

## Present in `src/`, outside the current `src/main.cb` registration closure

- [`src/frontend/token.cb:2`](../src/frontend/token.cb#L2) imports
  `<std::vector>`. The module-name grammar currently accepts one identifier;
  hierarchical module names are explicitly an open item (03, “Source Files,
  Modules, and Imports”). This file is not registered by the current `main.cb`
  source graph. Its standalone validity is unverified.
