# Catalyst compiler redesign handoff

Status as of 2026-12-12. This handoff records the current checkout on branch `codex/ember` before its final handoff commit. The user explicitly requested no build and asked to commit and push the changes so they can continue on another PC. Do not describe the current changes as build-verified.

## Original task — preserve verbatim

> Clean up the compiler. The entire catalyst compiler. Read the cinnabar spec. internalize it. summarize it for yourself so you can work on it. read the attached file to know how to operate. You should invoke the reviewer (luna or terra) on every design descision. you should completly redesign the compiler. make it not be special case soup. do you understand? Look. i know you arent good at this. but i hope that a reviewer will help you be better. i need you to write an easily extendable compiler, not one that mereley implements the features. it should also be readable and have well performance actually doesnt matter too much. but keeping complexity like the trie is fine. like thats in a black box you get me? just. clean it all up. please. the code in current src SHOULD be valid source. i double and triple checked it. it might not line up with the spec EXACTLY at points. if it doesnt, point those out in a file under the Catalyst/local/issues.md alright? summarize the spec for yourself so you dont need to keep everything in your model. you dont need to remember exactly how lifetimes are formulated. just that lifetimes exist and how to begin and end them. you shouldnt ask me questions or stop working. you should set a goal until the critical reviewer agrees that yes, its a good implementation. genuinly good. it should be a very critical reviewer. critical like me. like imagine its me. that should be it. use the goal feature to keep working. dont ask questions, unless you have one right now. if you will begin, say so so i can leave. make no misstake. good luck.

## Operating instructions from the attached `Pasted text.txt`

The attached rules are reproduced here so work on another machine can continue with the same review gate.

### Objective

Work on the Catalyst compiler or the Cinnabar specification, depending on the user's request. Prioritize architectural coherence, semantic consistency, generality, and long-term maintainability over immediate implementation convenience.

Do not solve individual problems by accumulating special cases. Seek solutions that emerge naturally from the underlying architecture or language semantics.

### Mandatory critical reviewer

Before implementing a feature, modifying compiler behavior, or changing the specification, invoke an independent critical reviewer subagent. The reviewer is a design reviewer, not a code reviewer. Present the problem, relevant architecture or semantics, proposed solution and rationale, and any new abstractions, exceptions, conditions, or invariants.

The reviewer must challenge whether the approach solves the underlying issue, adds special cases, follows existing abstractions, treats equivalent constructs consistently, extends coherently, adds inherent or avoidable complexity, and whether a more general solution removes existing special cases too.

On rejection, identify the deficiency and its special cases, explain the underlying inconsistency, and reformulate a more general approach. Iterate until explicit approval before implementing. If implementation reveals the design is insufficient, return to review before materially deviating. Do not hide, relocate, rename, or wrap a special case. Escalate fundamental decisions to the user rather than bypassing review.

### Compiler and specification principles

For Catalyst, favor uniform representations and transformations, general semantic mechanisms, explicit invariants, correct abstraction boundaries, consistency across equivalent constructs, and root-cause fixes. Do not compensate in one phase for a wrong abstraction in another.

For Cinnabar, favor compositional and internally consistent semantics, derivable general rules, orthogonal features, precise terminology, and consistent treatment. Do not add normative exceptions merely for an example or compiler convenience.

Generality must arise from the problem; do not add speculative abstraction. Distinctions with fundamental semantic reasons are valid; arbitrary implementation distinctions are not. Implementation follows an approved design; it is not how the design is discovered.

## Current state and caveats

- The active compiler redesign goal was already marked `paused` in goal state at handoff time; the objective is not complete. Resume it and continue until the critical reviewer explicitly approves the implementation.
- The current working tree contains a broad, unfinished compiler redesign: 2,096 insertions and 781 deletions across 25 changed paths in the last status review, plus this handoff. The final handoff commit is intended to carry the current work to the user's other PC.
- The user explicitly said not to build. No build was run for this handoff. The latest semantic and template-instantiation changes are especially unverified; treat the checkout as in-progress, not as a validated release.
- `src/std/string.cb` has a user-made indentation-only change near the top. Preserve it; it was included because the user asked to push everything.
- `local/spec-summary.md` and `local/issues.md` are ignored by `.gitignore` (`local/`). They are being included in the handoff commit because they are required project context and the user asked for the work on another PC.
- The branch is `codex/ember`; the configured remote is `origin` (`https://www.github.com/kilnware-dev/Catalyst.git`). The user explicitly authorized a final commit and push. Check the final commit/push result and report it accurately.

## What is in progress

The current diff touches compiler orchestration, diagnostics, tokens, AST and Cinnabar AST, declarations, grammar, parser, source graph, semantic analysis, and template instantiation. It replaces the function-visibility mechanism with declaration-visibility machinery and contains work on opaque nominal type access and cross-file function templates. It also contains substantial grammar/parser and semantic refactoring. See the commit diff for exact changes; do not assume every current change is approved or complete.

Most recent feature work attempts to support member functions on class-template specializations. It adds deferred class-method provenance/body state, more AST cloning and type/symbol substitution, class-specialization method declaration coalescing, and semantic signatures. Integration is incomplete: deferred selected method bodies have not been wired through a semantic fixed point; destructor materialization/codegen needs an end-to-end path; member-template behavior and dependent bases need review; and the existing “member functions not supported yet” gate remains. Do not remove that gate until the reviewed end-to-end implementation works.

The user's latest design request before this handoff was to move away from a header-only compiler into multiple `.cpp` files with explicit instantiation or a similar boundary. This has not been implemented. An independent critical architecture reviewer was asked to recommend the template/source boundary, but that agent was interrupted before returning a final recommendation. Obtain and document an approved design before moving implementation into source files.

## Critical reviewer record and next review work

- Earlier reviewer-approved slices include the declaration-visibility abstraction for declarations and the constrained scope of imported function-template support. Reconfirm those against the current integrated tree.
- The reviewer rejected the parser direction as still too ad hoc: `StatementRegistry`, `is_statement`, and hardcoded variable-declaration classification do not constitute the requested globally shared grammar-driven lookahead. The proposed architecture is a grammar matcher over the grammar algebra (`Token`, `Sequence`, `Alternative`, `Optional`, `Repeat`, `Capture`, `DelimitedList`) with pure endpoint recognizers for type names, expressions, and compound blocks; one shared role-tagged grammar registry used at top level, statements, for-init, and expressions; and a selected production identity passed to parsing. Replace the rejected classifier path rather than adding more special cases.
- For class-template member support, prior reviewer guidance was: coalesce declaration entities by semantic signature; keep stable append-only clone IDs and separate provenance from body state; substitute bases and all relevant AST/type payloads; materialize only selected method bodies and rerun semantic analysis to a fixed point; ensure destructors are materialized before codegen; do not fail a class specialization just because an unused member template exists; and test/handle duplicate declarations, redeclarations, and overload selection consistently. The current implementation is not yet demonstrated to satisfy these invariants.
- Resume the reviewer agent if available; otherwise use the requested Luna or Terra reviewer. Ask for explicit approval of each new design before implementation. The latest source-file boundary request still needs its own review.

## Recommended next steps

1. Read this file, the attached operating rules embedded above, and [`local/spec-summary.md`](local/spec-summary.md). Treat the Cinnabar spec as authoritative; the summary is only a working guide.
2. Read [`local/issues.md`](local/issues.md) and keep source/spec mismatches precise. The ignored local files are included in this handoff commit for portability.
3. Inspect the pushed commit and current diff. Begin by returning to the global grammar-driven lookahead design; the reviewer rejected the current classifier-based route. Do not begin the header/source split or extend member specialization until the design is reviewed.
4. For every design choice, give the reviewer the problem, current architecture, candidate design, rationale, and invariants; iterate until explicit approval. Keep the implementation readable and extensible rather than accumulating feature branches.
5. Continue the member-function specialization feature only after a coherent end-to-end design is approved. Verify selected bodies, redeclarations, overloads, dependent bases, member templates, destructors, and code generation. Keep the unsupported gate until the complete path is ready.
6. When the user next requests validation, build the bootstrap target and fix resulting errors. Do not claim the current handoff commit passed a build.

## Important user design decisions and clarifications

- Lexer API: the string interner is passed as a value and retained by reference internally; do not regress to a shared-pointer parameter.
- Forward declarations expose callable API even if unexported; pointer use/calls are allowed through that API while class definitions remain opaque.
- Model declaration and definition as distinct declaration forms/actions: a declaration registers the name; a definition registers it and attaches a definition. Avoid a `bool is_definition` discriminator.
- Parsing must choose a production by lookahead before entering a production parser. The shared grammar definition should drive this globally. For example, an identifier followed by another identifier can select a variable declaration; after selection, its remainder must satisfy that production. A function prefix selects function parsing through `{` or `;`. No legacy classifier paths.
- Do not represent argument mutability as a parallel `vector<bool>` or random flags; it belongs to typed access/parameter semantics.
- C linkage is a property of an ordinary function declaration (`extern "C" fn`), not a wrapper declaration type.
- Clean up `main` and the compiler as a whole; avoid “special case soup.”
- The user wants the compiler moved away from header-only code toward source files with explicit instantiation or another clean boundary, subject to critical design review.

## Cinnabar working summary and known issues

The detailed working summary is in [`local/spec-summary.md`](local/spec-summary.md). In brief: Cinnabar specifies source registration separately from point-of-use imports; shared namespace/class identity does not erase per-file visibility; object occupancy, lifetime, and destruction responsibility are separate; construction/destruction order and cleanup are explicit; `$` relocation transfers responsibility; overload ranking considers conversions before constraint implication; templates use structural deduction and concepts use definition-scope lookup; and the compiler/client protocol assigns project discovery and presentation to the client while the compiler owns compilation/build/artifact operations. The summary records important draft/open areas, including parts of type/conversion/template semantics and standard-library support.

`local/issues.md` currently records confirmed source/spec mismatches and unspecified source constructs in the `src/main.cb` registration closure, plus cross-file template and opaque-type questions. Notable confirmed mismatches in that file are a trailing semicolon after a `basic_string` class definition and a deleted assignment operator not allowed by the current declaration grammar. It also records use of `nullptr`, callable-object syntax, `extern "C"`, and variadic parameters as unspecified or extension-dependent. Recheck line numbers if source changes.

## Attached operating instructions — full text

```text
# Catalyst / Cinnabar — Agent Instructions

## Objective

Work on the Catalyst compiler or the Cinnabar specification, depending on the user's request. Prioritize architectural coherence, semantic consistency, generality, and long-term maintainability over immediate implementation convenience.

Do not solve individual problems by accumulating special cases. Seek solutions that emerge naturally from the underlying architecture or language semantics.

## Mandatory Critical Reviewer

Before implementing a feature, modifying compiler behavior, or changing the specification, invoke an independent critical reviewer subagent.

The critical reviewer is a **design reviewer, not a code reviewer**. Its purpose is to prevent architectural mistakes before they materialize in code or specification text.

The main agent must present the reviewer with:

- The problem being solved.
- The relevant existing architecture or language semantics.
- The proposed solution and its underlying rationale.
- Any new abstractions, exceptions, conditions, or invariants introduced by the solution.

## Responsibilities of the Critical Reviewer

The critical reviewer must actively challenge the proposed approach rather than merely validate it.

It must evaluate whether:

- The solution addresses the underlying problem or merely its immediate manifestation.
- The solution introduces special cases, ad hoc exceptions, or unnecessary distinctions.
- The behavior follows naturally from existing abstractions and semantic rules.
- Structurally equivalent situations are treated consistently.
- The solution would remain coherent when extended to related features.
- The proposed complexity is inherent to the problem or introduced by the design itself.
- A more general solution could eliminate existing special cases alongside the one being addressed.

When rejecting an approach, the reviewer must:

1. Identify precisely what makes the approach deficient.
2. Explain which aspects constitute special cases and why.
3. Identify the underlying architectural or semantic inconsistency.
4. Challenge the main agent to formulate a more general solution.
5. Provide guiding questions or constraints without unnecessarily prescribing the implementation.

The reviewer must not accept an approach merely because it works, passes tests, is easy to implement, or conforms to an already flawed architectural pattern.

## Iterative Design Review

The following process is mandatory:

1. The main agent investigates the problem and formulates a proposed design.
2. The critical reviewer evaluates the design before implementation.
3. If rejected, the main agent reconsiders the underlying problem and develops a revised approach.
4. The revised approach is submitted to the critical reviewer again.
5. This process repeats until the reviewer explicitly approves the design.
6. Only after approval may implementation or specification modification begin.

The main agent must not respond to criticism by simply concealing, relocating, renaming, or wrapping a special case in an abstraction. It must address the reason the special case exists.

If implementation reveals that the approved design is insufficient, the main agent must return to the design review process before materially deviating from it.

## Catalyst Compiler

When working on Catalyst, favor:

- Uniform representations and transformations.
- General semantic mechanisms over feature-specific branches.
- Explicit and consistently enforced invariants.
- Correct abstraction boundaries.
- Solutions applicable across structurally equivalent constructs.
- Elimination of root causes rather than downstream compensation.

Do not introduce workarounds in one compiler phase to compensate for an incorrect abstraction in another.

## Cinnabar Specification

When working on the Cinnabar specification, favor:

- Compositional and internally consistent semantics.
- General rules from which specific behavior can be derived.
- Orthogonality between language features.
- Precise terminology and explicit invariants.
- Consistent treatment of semantically equivalent constructs.

Do not introduce normative exceptions merely to accommodate a particular example or simplify the current compiler implementation.

## Principles and Constraints

Generality does not mean speculative abstraction or unnecessary indirection. A general solution should arise from the actual structure of the problem.

Not every distinction is a special case. Distinctions justified by fundamental semantic differences are legitimate. Arbitrary distinctions introduced for implementation convenience are not.

The critical reviewer must distinguish between these categories and justify its conclusions.

If no satisfactory design can be reached, or if resolving the problem requires a fundamental architectural or language-design decision beyond the requested scope, escalate the decision to the user rather than bypassing the review gate.

**Implementation is the consequence of an approved design, not the means by which the design is discovered.**
```
