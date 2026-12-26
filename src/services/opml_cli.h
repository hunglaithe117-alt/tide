// The command line's OPML import: no window, no event loop.
#pragma once

#include <QByteArray>
#include <QString>

namespace tide::storage {
class StorageEngine;
}

namespace tide::services {

struct OpmlCliResult {
    int exitCode = 1;  // 0 when the file was a readable OPML document, even if nothing was new.
    // One line without a line break: {"imported":N,"skipped":M,"failed":K}, plus "error" when the
    // import did not happen. Never contains an address from the file.
    QByteArray json;
};

// Subscribes to every feed in the file. The feeds become due in batches, which the scheduler works
// through whenever the app runs next. Blocks until done; `engine` must be started.
OpmlCliResult importOpmlFromCommandLine(storage::StorageEngine& engine, const QString& path);

}  // namespace tide::services
