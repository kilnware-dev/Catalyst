# Contributor instructions

## Commits

- Commit at a coherent checkpoint: after a focused feature, fix, or documentation change is complete and its relevant checks pass. Commit before switching branches or handing off substantial work. Do not make a commit for every small edit, and do not let unrelated finished work accumulate into one large commit.
- Keep each commit focused on one purpose. Review `git diff --staged` before committing and leave unrelated user changes unstaged.
- Use a short imperative subject in the form `type(scope): summary`, for example `feat(parser): report expected tokens` or `fix(semantic): reject invalid call arguments`. Use `docs`, `build`, `refactor`, or `test` when those better describe the change.
- Run the relevant build or checks before committing when practical. If a check cannot run, say why in the handoff and do not claim it passed.
- Do not commit generated binaries, temporary files, credentials, or secrets. Do not push unless explicitly requested.
