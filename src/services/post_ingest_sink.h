// What the ingest pipeline tells other services once a feed's articles are stored.
#pragma once

#include <QVector>
#include <QtGlobal>

namespace tide::services {

struct PostIngestEvent {
    qint64 feedId = 0;
    // The feed's first successful fetch. Its back catalogue is not news, so nobody is notified.
    bool firstImport = false;
    QVector<qint64> insertedIds;
    QVector<qint64> updatedIds;
    // Subset of insertedIds a rule's "notify" action matched.
    QVector<qint64> ruleNotifyIds;
};

class IPostIngestSink {
public:
    virtual ~IPostIngestSink() = default;

    // Called on the UI thread, once per feed fetch that inserted or updated something, and only
    // after its transaction has committed. Must return quickly.
    virtual void articlesCommitted(const PostIngestEvent& event) = 0;

    // A rule that was decided later, such as one the AI evaluates, asks for a notification about
    // articles an earlier event already listed. UI thread, after the rule's changes committed.
    virtual void lateRuleNotification(const QVector<qint64>& articleIds) { Q_UNUSED(articleIds) }
};

}  // namespace tide::services
