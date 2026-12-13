# Tide

A **100% free, zero-limit, local-first** RSS / Atom / JSON Feed reader for macOS, written in C++20 with Qt 6.

Unlike cloud-gated feed readers such as `/Applications/Feeder.app` (feeder.co), Tide has **no tiers, no paywalls, and no artificial limits**: unlimited feeds, 1-minute minimum polling, configurable/unlimited retention, full-text search across every stored article and note, nested folders, tags, rules & filters, duplicate grouping, full-text article extraction, daily briefing & local dashboard, unlimited macOS TTS, native source adapters (YouTube, Mastodon, Bluesky, Telegram, Google News, HTML scrape, IMAP newsletters), webhook integrations, static RSS/HTML publishing, opt-in BYO-key AI, and optional self-hosted sync.

Status: **Detailed Design complete** (baseline + 8 implementation specifications under `docs/design/`).

## Documentation

| File | Contents |
|---|---|
| [docs/feature-scope.md](docs/feature-scope.md) | Complete free & unlimited capability specification and engineering milestones (`M1`–`M5`) |
| [docs/architecture.md](docs/architecture.md) | Reconciled v0.2 system architecture: strict dependency DAG, threading, budgets, ADRs |
| [docs/schema.sql](docs/schema.sql) | Verified SQLite v1 baseline schema (`001_init.sql` source of truth) |
| [docs/design/README.md](docs/design/README.md) | Detailed Design index (specs `01`–`08`) and Requirement Traceability Matrix |

## Migration from Feeder

Export your subscriptions from Feeder (`Settings → Import/Export → Export OPML`) and import the OPML file into Tide. Nested folders are preserved automatically; no Feeder account or API is used.

## Build (Conan 2 + CMake)

See [docs/design/01-module-and-build-spec.md](docs/design/01-module-and-build-spec.md) for the strict CMake target graph, Conan 2 profile, and macOS bundle verification gate.

```sh
conan install . -of build -s build_type=Release --build=missing
cmake --preset conan-release
cmake --build --preset conan-release
ctest --preset conan-release
```

Qt 6 is linked dynamically under LGPLv3. Other dependencies: `libxml2` (MIT), `SQLite` (public domain), `lexbor` (Apache-2.0), `spdlog` (MIT), `Catch2` (BSL-1.0).
