---
phase: 3
name: core-parsing
domain: backend
depth: L3
status: plan_pending_review
depends_on: [phase-1-foundation]
plan_review: pending
plan_revision_approved: null
approved_by: null
approved_at: null
exit_criteria_met: false
---

# Phase 3 — Parser, sanitizer, extractor core, OPML

## Goal

Turn hostile bytes into safe, searchable articles: a hardened `libxml2` feed parser, a
single-pass `lexbor` sanitizer that is also the plain-text extractor, the `QTextBrowser`
media transform, and recursive OPML — each with a checked-in corpus that fails loudly.

Runs in parallel with phase 2 (disjoint write scopes; both consume T1.2 types).

## Why it exists

This is the security boundary that makes "render untrusted HTML in a desktop app" defensible.
It is also the part most likely to be quietly wrong: `08 §2` exists because regex sanitizers
and naive `<!ENTITY` substring checks are the standard failure, and the prototype in
`wip/pass-1` does both.

## Tasks

| # | Task | Blocking | Est. | `08 §2` coverage |
|---|---|---|---|---|
| T3.1 | [XML feed parser + hardening](tasks/T3.1-xml-feed-parser.md) | YES | 8 h | feeds: RSS 0.91/1.0/2.0, Atom, XXE, billion-laughs, CDATA false positive |
| T3.2 | [JSON Feed, dates, GUID fallback](tasks/T3.2-json-feed-dates-guids.md) | YES | 5 h | JSON Feed 1.1, encodings, date formats, future clamp |
| T3.3 | [HtmlSanitizer (lexbor)](tasks/T3.3-html-sanitizer.md) | YES | 8 h | html: XSS golden twins, dimensions, URL schemes |
| T3.4 | [Reader HTML transform](tasks/T3.4-reader-html-transform.md) | NO | 4 h | html: `<picture>`/`srcset`/`<video>`/`<audio>` |
| T3.5 | [OpmlService](tasks/T3.5-opml-service.md) | YES | 6 h | opml corpus, 3-level round-trip |
| T3.6 | [SearchQueryParser](tasks/T3.6-search-query-parser.md) | NO | 5 h | query safety + filter grammar |

## Exit criteria

- [ ] Every `08 §2.1` feed case passes, including `cdata_mentions_entity.xml` **succeeding**
      and `xxe_file_disclosure.xml`/`billion_laughs.xml` rejected in < 50 ms.
- [ ] Every `08 §2.2` input has a `.expected.html` and `.expected.txt` twin, and the
      sanitizer output is byte-identical to the twin.
- [ ] Sanitizer and parser are `tide_core`-only: no `QTextDocument`, no `QImage`, no network.
- [ ] OPML round-trips a 3-level Feeder-shaped export with zero loss and dedupes canonical
      URLs.
- [ ] Fuzz seed corpora (`tests/fuzz/corpus/{feed_parser,html_sanitizer,opml_import,search_query}/`)
      are committed and exercised by unit tests (the four Homebrew-LLVM `libFuzzer` binaries
      build and run in `T8.1`, D-011).

## Lanes

- Serial: T3.1 → T3.2 → T3.3 (shared `lexbor`/`libxml2` helpers and the corpus layout).
- Parallel after T3.3: T3.4 ∥ T3.5 ∥ T3.6 (disjoint files: `core/reader_html.*`,
  `services/opml_service.*`, `core/search_query.*`).

## Verification budget

| Claim | Check | Cap |
|---|---|---|
| Hardened XML parsing | `ctest -R feed_parser` over the corpus; XXE/bomb timed < 50 ms with a memory ceiling | 2 h |
| Sanitizer has no bypass | `ctest -R sanitizer` golden twins + a mutation loop over 20 payloads | 2 h |
| Reader transform is faithful | `ctest -R reader_html` golden twins | 1 h |
| OPML fidelity | `ctest -R opml` round-trip + duplicate/invalid cases | 1 h |
| Query parser cannot inject | `ctest -R search_query` + fuzz seed corpus compiles | 1 h |

## Rollout / rollback

Pure functions with corpus tests; no persisted state. `article.content_html` produced by a
bad sanitizer is a security incident, not a rollback — hence the golden twins gate the phase.

## Risks

- **`lexbor` API churn** across 3.0.x; pin exactly and wrap in a thin `lxb` helper namespace
  so an upgrade touches one file.
- **Golden twins are brittle** to whitespace; compare after a canonical serialization step and
  keep the twin generation script in the repo so a legitimate change is a one-command diff.

## Human review

Gate: the two security cases (XXE rejected, CDATA false-positive accepted) and the full XSS
twin diff, quoted from the test run.
