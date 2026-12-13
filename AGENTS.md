# Contributor instructions

## Commits

- Commit at a coherent checkpoint: after a focused feature, fix, or documentation change is complete and its relevant checks pass. Commit before switching branches or handing off substantial work. Do not make a commit for every small edit, and do not let unrelated finished work accumulate into one large commit.
- Keep each commit focused on one purpose. Review `git diff --staged` before committing and leave unrelated user changes unstaged.
- Use a short imperative subject in the form `type(scope): summary`, for example `feat(parser): report expected tokens` or `fix(semantic): reject invalid call arguments`. Use `docs`, `build`, `refactor`, or `test` when those better describe the change.
- Run the relevant build or checks before committing when practical. If a check cannot run, say why in the handoff and do not claim it passed.
- Do not commit generated binaries, temporary files, credentials, or secrets. Do not push unless explicitly requested.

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
