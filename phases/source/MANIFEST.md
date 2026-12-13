# Pinned design source

Verbatim copy of the design suite at plan_revision 1 (2026-12-13). The working tree under
`docs/` was dirty (untracked `docs/design/`, modified `schema.sql`, `architecture.md`,
`feature-scope.md`), so the copy — not the repo — is the authority for every section number
cited by a task file.

| Pinned file | Origin |
|---|---|
| `architecture.md` | `docs/architecture.md` |
| `feature-scope.md` | `docs/feature-scope.md` |
| `schema.sql` | `docs/schema.sql` |
| `design-README.md` | `docs/design/README.md` |
| `01-module-and-build-spec.md` … `08-testing-and-verification-spec.md` | `docs/design/01…08` |

Verify:

```sh
cd phases/source && shasum -a 256 -c SHA256SUMS
```

Expected: 12 `OK` lines. A mismatch means the pin was edited without a `plan_revision`
bump — stop and run the drift protocol in `phases/README.md §9`.

## Known edits applied by T0.1

Phase 0 amends the copy for the defects listed in `DECISIONS.md` D-010 **and mirrors them
into `docs/`**. Until T0.1 runs, this copy is the unamended design as delivered.
