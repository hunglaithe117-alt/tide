# Tide

A local-first RSS / Atom / JSON Feed reader for macOS, written in C++20 with
Qt 6. It replaces the free tier of the feeder.co app installed on this machine
(`/Applications/Feeder.app`) with an app that has no feed limits, no forced
30-minute polling, no 50-post cap, full-text search, folders, tags,
notifications, and a path to feeder.co Plus/Pro reading features.

Status: **architecture design**. No implementation yet.

## Documents

| File | Contents |
|---|---|
| [docs/architecture.md](docs/architecture.md) | System design: layers, threads, ingestion, storage, UI, security, build (Conan 2 + CMake), roadmap |
| [docs/feature-scope.md](docs/feature-scope.md) | feeder.co tier matrix, what Tide must match, migration via OPML |
| [docs/schema.sql](docs/schema.sql) | v1 SQLite baseline (FTS5, rules, outbox) |

## Why reimplement

The installed Feeder is the iPadOS React Native build running on macOS; the
subscriptions live in feeder.co's cloud. Nothing is portable except the OPML
export. Tide imports that OPML and fetches everything directly, locally.

## Scope

- **v1** — add feed by URL/OPML, folders, unread, article list + reader,
  star, search, background polling with conditional GET and backoff,
  notifications, dark mode, keyboard navigation.
- **v2** — tags, rules/filters, duplicate filter, retention, full-text
  extraction, digest, notes, TTS.
- **v3** — extra source adapters, webhook integrations, static publishing,
  optional AI summaries/translation, optional self-hosted sync.

Non-goals: team sharing, hosted newsletters, billing, cloud sync of feeder.co,
mobile clients.

## Build (planned)

Conan 2 + CMake. Qt 6.12 comes from ConanCenter as a prebuilt macOS arm64
package (`shared=True`); SQLite is built with FTS5 enabled.

```sh
conan install . -of build -s build_type=Release --build=missing
cmake --preset conan-release
cmake --build --preset conan-release
```

Qt is used under LGPLv3 and linked dynamically. Other dependencies: libxml2
(MIT), SQLite (public domain), lexbor (Apache-2.0), spdlog (MIT), Catch2 (BSL).
