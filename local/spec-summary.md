# Cinnabar specification summary for Catalyst work

This is a working summary of `Cinnabar/docs/spec/sections/01` through `09` at the
2026-12-11 checkout. Section 09 is informative and its proposals are not normative.
This summary is not authoritative; the specification remains so.

## Scope and conformance

Cinnabar specifies language syntax and semantics, project/build configuration,
and a compiler-to-project-client protocol. A well-formed program must satisfy
syntax and static semantics. Violating a static rule makes the program
ill-formed and requires a diagnostic. Violating an execution requirement is
undefined behavior unless the spec says otherwise. Several areas are
explicitly open; an open item is not permission to invent arbitrary behavior.

## Sources, targets, modules, and lookup

- A target's registered Cinnabar files form one translation unit, but each file
  is parsed separately and keeps its own import environment.
- `include "file.cb";` adds a file to the target registration closure; it does
  not textually include it or make its declarations visible. Registration is
  canonical-path based, deduplicated, cycle-safe, and independent of parse
  order.
- `import "file.cb";` exposes that registered file's exported declarations at
  and after the import point. Imports do not register sources. Repeated paths
  to one declaration expose the declaration identity once.
- `export import` re-exports an imported interface. Re-export and module
  aggregation cycles use a least fixed point.
- The compiler's current cross-file function-template support is narrower than
  these language rules: visible imported unconstrained, fixed-arity ordinary
  function templates can be selected and instantiated. A visible imported
  constrained template or template with an unsupported signature pattern that
  could affect selection is diagnosed at the call site; hidden or unused
  templates do not trigger the former whole-target template gate.
- A module is a target-global aggregate import interface, not a namespace,
  declaration owner, or source-membership rule. Only imports inside its body
  contribute declarations to that interface.
- Namespace/class entity identity is shared across target files, while
  visibility remains governed by each file's imports and lookup point. Namespace
  declarations may be used before declaration in their file; block declarations
  may not. Argument-dependent lookup is explicitly absent.
- The spec does not yet say whether a visible declaration exposes the nominal
  identity of an otherwise unexported class. The implementation supports exact
  `C*`, `C&`, and `C$` opaque forms through visible declarations and
  non-template alias chains without exposing the class definition. It does not
  extend opacity to class-template specializations or nested type compositions.
- Namespaces may be nested with `::`. Class lookup has private/protected/public
  declaration spaces; lookup and accessibility are separate decisions. Bases
  are non-virtual, may be ambiguous through repeated paths, and derived-to-base
  conversions are only for accessible, unambiguous pointers/references.

## Types, objects, and lifetimes

- Built-in types include `void`, `bool`, fixed-width signed/unsigned integers,
  `usize`, `ptrdiff`, `f32`, `f64`, and character code units. `void` is not an
  object type. Types compose through pointers and ordinary (`&`) or temporary
  (`$`) references; arrays arise in declarations. `const`/`mut` qualify the
  immediately following type. Aliases name the resolved type rather than a new
  type identity.
- An object has type, size, alignment, address, storage occupancy, and lifetime.
  Storage availability and object occupancy are distinct. Construction creates
  objects; allocating bytes alone does not. Lifetime begins when construction
  succeeds. Occupancy ends only when destruction or construction-failure
  cleanup completes, or through specified abandonment/relocation operations.
- A complete object contains base/member/array subobjects, each with its own
  lifetime. Class construction order is bases in clause order, then non-static
  fields in declaration order. Destruction runs fields then bases in reverse
  order; arrays destroy elements in reverse index order.
- Destruction responsibility is a separate obligation, with at most one
  bearer. A block variable identity initially bears it; `new` does not schedule
  destruction. Ordinary references designate without owning. Temporary
  references may bear responsibility and expire at the end of their full
  expression or call-argument lifetime. A bearer destroys the object when its
  lifetime ends unless responsibility has been transferred or discharged.
- `$` relocation yields a temporary reference and transfers or acquires
  responsibility. Direct relocation marks that identity relocated; later uses
  through that binding are ill-formed, and reachable control-flow joins must
  agree on relocation/responsibility state (including loop back edges).
  Indirect relocation through an ordinary reference/pointer requires no
  existing bearer and does not change static identity state.
- Move construction from a responsibility-bearing temporary reference creates
  a separate destination. On success it consumes the source responsibility and
  ends source lifetime/occupancy without invoking the source destructor. A
  selected move cannot fall back to copy. Member relocation specifically
  default-initializes replacement storage, moves the selected member to
  independent result storage, then moves replacement into the original member
  position as one operation; the enclosing object remains alive. Base
  subobjects cannot be independently relocated.
- Construction failures carry exact typed payloads. Cleanup destroys only
  successfully constructed subobjects, in reverse order, before propagation or
  dispatch. A compound `?? { case ...: statement }` dispatch is exhaustive over
  the alternatives/failure types it handles. Abbreviated `?? Type` extracts
  that alternative or propagates the other one by exact type.
- Object lifetime is not a general memory-safety guarantee. The spec leaves
  pointer designation after storage reuse, several temporary materialization
  contexts, some construction/destruction accesses, and other memory details
  open.

## Expressions, calls, and statements

- Expression precedence and grouping are specified independently of whether
  operators are built in or overloaded. Calls evaluate receiver then arguments
  left-to-right; temporary-reference parameters bind in order and expire in
  reverse order. `@` explicitly requests mutable argument/receiver access where
  the selected parameter requires it; constructor arguments use the same
  marker rule, while operator notation has its stated exemption.
- Expression statements cannot silently discard arbitrary non-void results;
  `discard` is explicit, with narrow statement exceptions for assignments,
  increments, and declarations marked `discard`.
- Conversions are explicit by default. Overload candidates come from ordinary
  lexical/class/namespace lookup and imports, not argument-associated
  namespaces. Viability includes arity, template deduction, argument
  conversions, mutable markers, and explicit constraints. Conversion sequences
  are ordered by exact/promotion/conversion/user-defined rank and compared
  componentwise. Constraint implication only orders otherwise tied candidates;
  function-template parameter-pattern specificity is not compared. Deleted
  functions remain candidates, and selected-body errors do not cause fallback.
- `return`, `raise`, and `yield` establish results before scope cleanup. Scope
  cleanup exits innermost scope first and destroys responsible objects in
  reverse successful-initialization order. Loops, switches, branch scopes,
  and a limited static-reachability model are specified.

## Templates and concepts

- Function, class, alias, and concept declarations may be parameterized by type
  and compile-time value parameters. Class specializations have identity from
  the primary template and resolved arguments; aliases do not create new types.
- Function-template deduction happens before conversions, considers only
  supported structural patterns and independently typed arguments, requires
  all deductions of one parameter to agree, applies defaults afterward, and
  does not deduce from return type or current constraint truth. Supported
  packs include cardinality, indexing, and limited name-only expansion.
- Concepts check structural operation requirements without type opt-in.
  Requirements use the constrained declaration's definition-scope lookup,
  match semantic signatures without conversions, and do not add names to normal
  lookup. Recursive evaluation is coinductive for the same concept, canonical
  arguments, and lookup environment. Explicit constraints participate in
  overload ordering only after conversion ranking; implicit body obligations
  are diagnosed after selection.

## Compiler interface and project system

The compiler owns source/dependency discovery, semantic analysis, build graph,
code generation/linking, artifact publication, and diagnostics. Clients own
project/workspace discovery, request communication, presentation, artifact
execution, and applying install plans. Project format v1 uses YAML `2026.12`;
the required compiler interface is one JSON-lines request/response process per
invocation with `describe`, `configure`, `build`, `check`, `artifact`, `release`,
`diagnostics`, `resolve`, `update`, `test`, `install-plan`, and `clean` operations.
Project configuration does not itself authorize running tools or artifacts.

## Informative proposals

Section 09 contains design notes only. Its possible compile-time number-literal
type and user-defined numeric literal suffixes are proposals, with representation,
syntax, and semantics still undecided; they must not be treated as language rules.

## Important open or draft areas

The spec leaves parts of lexical rules, literal encodings and numeric typing,
function types, pointer/reference operations, many conversions, value-template
equivalence, some constructor/initializer details, unions/enums, operation
requirements, constraint normalization, template parsing/instantiation timing,
and the standard library incomplete. The compiler should not silently turn
these open points into language requirements. When current `src/*.cb` uses a
construct absent from or contradicted by the spec, record the precise location
and label it as a confirmed contradiction or an unspecified/spec-open use in
`local/issues.md`.
