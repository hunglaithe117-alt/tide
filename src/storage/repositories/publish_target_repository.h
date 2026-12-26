// The `publish_target` table: folders on disk that mirror a view as static files.
#pragma once

#include <QString>
#include <QVector>

#include <optional>

#include "storage/database.h"

namespace tide::storage {

struct PublishTarget {
    enum class Source { All, Folder, Tag, SavedSearch };
    enum class Refresh { OnChange, Timer, Manual };

    qint64 id = 0;
    QString name;
    Source source = Source::All;
    qint64 sourceId = 0;  // Folder, tag or saved search id; unused for All.
    QString outputDir;    // Canonical and absolute.
    bool rss = true;
    bool html = true;  // At least one of rss and html is always written.
    bool jsonFeed = false;
    Refresh refresh = Refresh::OnChange;
    int intervalMinutes = 30;  // Refresh::Timer only.
    int maxItems = 100;
    qint64 lastPublishedAt = 0;
    QString lastError;
    bool enabled = true;
    qint64 createdAt = 0;
};

class PublishTargetRepository {
public:
    explicit PublishTargetRepository(Database& db);

    std::optional<StorageError> insert(const PublishTarget& target, qint64* id);

    // Everything the user configures; the last run's result and created_at stay.
    std::optional<StorageError> update(const PublishTarget& target);

    std::optional<StorageError> remove(qint64 id);

    // By name.
    std::optional<StorageError> list(QVector<PublishTarget>* out);
    std::optional<StorageError> get(qint64 id, PublishTarget* out, bool* found);

    // An empty `error` records a success at `now`; otherwise only the error changes.
    std::optional<StorageError> recordResult(qint64 id, qint64 now, const QString& error);

private:
    Database& db_;
};

}  // namespace tide::storage
