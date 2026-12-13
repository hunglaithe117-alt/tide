# 00 — Scaffold Disposition (`wip/pass-1`)

**Branch:** `wip/pass-1` · **Commit:** `d9d5c6f` — *WIP: Pass 1 scaffold, VS Code setup,
Conan/CMake skeleton* · **State:** parked, never merged, no further commits.

The branch is a 1,383-line prototype that cannot become the product base: one monolithic
`tide_app` target linking Core/Gui/Widgets/Network/SQLite, and a `QTextDocument` sanitizer
(banned by `01 §2` / `04 §2`). Two files encode real design work and are worth reading as
reference. Verdicts are per path; `reference` means **read, do not merge**.

## Verdict table

| Path | Verdict | Reason |
|---|---|---|
| `src/core/feed_parser.cpp` (336 L) | reference | libxml2 walker shape for RSS/Atom/JSON; replaced by T3.1–T3.2 against `04 §1`. No XXE/entity guards, no corpus tests. |
| `src/core/feed_parser.h` (18 L) | reference | Same parser's interface; the real signature is frozen in T1.2/T3.1. |
| `src/core/types.h` (47 L) | reference | Early `Feed`/`Article` fields; superseded verbatim by T1.2 from `02 §1` (which adds `hasTags`, `position`, `ExtractStatus`). |
| `src/core/html_utils.cpp` (65 L) | discard | Uses `QTextDocument` + `QTextEdit` — Gui-only, banned off the UI thread (`01 §2`). Replaced by the `lexbor` sanitizer (T3.3). |
| `src/core/html_utils.h` (15 L) | discard | Same module. |
| `src/storage/database.cpp` (355 L) | reference | Schema bootstrap and pragma ordering (auto_vacuum before tables) informed T0.3/T1.3, but it opens a second connection and has no migration runner, repository layer, or FTS5 triggers. |
| `src/storage/database.h` (43 L) | reference | Same module's interface; replaced by `StorageEngine::submit(priority, fn)` (T1.4). |
| `src/net/fetcher.cpp` (49 L) | discard | Single-lane, `readAll()` at `finished()` with no streaming cap, no SSRF guard, no redirect policy. Replaced by T2.1/T2.2. |
| `src/net/fetcher.h` (27 L) | discard | Same module. |
| `src/ui/main_window.cpp` (276 L) | discard | 3-pane prototype built against the monolithic target; the real MainWindow is rebuilt in T4.1 against `05`. |
| `src/ui/main_window.h` (44 L) | discard | Same module. |
| `src/app/main.cpp` (32 L) | discard | No `--smoke`, no single-instance guard; replaced by the T0.4 placeholder and then T4.1. |
| `CMakeLists.txt` (47 L) | discard | Single `tide_app` target; replaced by the T1.1 target graph. |
| `conanfile.py` (24 L) | discard | No lockfile, no FTS5 option, no layout; replaced by T0.2. |
| `resources/resources.qrc` (5 L) | discard | No migration resource; replaced by the T0.4 qrc. |
| `.clang-format`, `.editorconfig` | keep-on-main (already present) | The branch copies of both are identical in intent to the files already on `main`; nothing to port. |
| `.vscode/extensions.json`, `.vscode/launch.json`, `.vscode/settings.json`, `.vscode/tasks.json` | keep-on-main (already present) | Editor configuration only; `main` already carries the same setup. |
| `README.md` | reference | One paragraph describing the spike; superseded by the root README and this plan. |
| `docs/architecture.md`, `docs/feature-scope.md`, `docs/schema.sql` | superseded | The branch predates the design suite. `main` copies are the source of truth and the T0.1/T0.3 edits are applied there only. |
| `.gitignore` | superseded | `main` already ignores `build/` and `.slim/deepwork/`. |

That is all 26 paths on the branch: 16 `reference`/`discard` verdicts cover the prototype
sources, 6 paths are already on `main`, 4 are documentation superseded by the suite.

## What may be read during implementation

- `feed_parser.cpp` for the libxml2 node-walk shape (T3.1), never for correctness.
- `database.cpp` for the fresh-DB pragma ordering already captured in `02 §3.1`.

Everything else is history. No prototype code is copied into `src/`; T1.1's target-purity
assert would refuse the `QTextDocument` path anyway.

## Branch fate

Parked. No merge, no further commits; this document is the record. Delete only after the
phase-1 gate, when the reference reading is done.
