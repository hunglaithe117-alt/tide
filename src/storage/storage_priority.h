// The two lanes of the storage command queue (02 §4.1).
#pragma once

namespace tide::storage {

// 02 §4.1 — which lane a submitted command lands in. Interactive is the UI's lane: page loads,
// article detail, search, mark read/star, undo, add feed. Background is everything that may
// take longer than a frame: scheduler ingest, retention and fetch_log pruning, sync and the
// 256-page backup ticks (02 §6.3). Interactive drains first; the starvation guard in
// StorageThread::takeNext() lets one Background command through after eight Interactive ones.
enum class StoragePriority {
    Interactive,
    Background,
};

}  // namespace tide::storage
