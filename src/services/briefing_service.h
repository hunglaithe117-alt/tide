// "What is new": the articles of a recent window, grouped by folder and feed or by tag.
//
// Lives on the UI thread. Reading and grouping both happen on the storage thread.
#pragma once

#include <QFuture>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QVector>

#include <functional>

#include "core/types.h"

namespace tide::storage {
class StorageEngine;
}

namespace tide::services {

// Older articles of a very busy window are left out; Briefing::truncated says so.
inline constexpr int kMaxBriefingArticles = 2000;

enum class BriefingWindow { Today, Last24Hours, Last7Days };
enum class BriefingGrouping { FolderAndFeed, Tag };

// One feed, or one tag.
struct BriefingGroup {
    QString key;  // Stable across reloads: "feed:12", "tag:3" or "untagged".
    QString title;
    int unread = 0;
    // Starred articles first, then tagged ones, then the rest; newest first within each.
    QVector<tide::ArticleListItem> items;

    QVector<qint64> articleIds() const;
};

struct BriefingSection {
    QString key;    // "folder:4", "unfiled" or "tags".
    QString title;  // "News / Tech" for a nested folder. Empty for unfiled feeds and for tags.
    QVector<BriefingGroup> groups;
};

struct Briefing {
    QVector<BriefingSection> sections;  // Never contains an empty section or group.
    qint64 since = 0;
    int articleCount = 0;  // Distinct articles: with tag grouping one can be in several groups.
    int unreadCount = 0;
    bool truncated = false;
    QString error;  // Empty on success.
};

class BriefingService : public QObject {
    Q_OBJECT

public:
    using Clock = std::function<qint64()>;  // Epoch seconds.

    // `engine` must be started and outlive the service.
    explicit BriefingService(storage::StorageEngine& engine, Clock now = {},
                             QObject* parent = nullptr);

    QFuture<Briefing> build(BriefingWindow window, BriefingGrouping grouping);

    // Local midnight for Today, otherwise a rolling window.
    static qint64 windowStart(BriefingWindow window, qint64 now);

signals:
    // Articles or feeds changed. Sent at most twice a second.
    void changed();

private:
    storage::StorageEngine& engine_;
    Clock now_;
    QTimer changeTimer_;
};

}  // namespace tide::services
