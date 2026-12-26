// Static publisher: writes RSS 2.0, JSON Feed 1.1, self-contained HTML, and an embeddable HTML
// widget into a user-chosen output directory, atomically and confined to that directory.
#pragma once

#include <QByteArray>
#include <QFuture>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVector>

#include <functional>
#include <memory>

#include "services/post_ingest_sink.h"
#include "storage/repositories/article_export_repository.h"
#include "storage/repositories/publish_target_repository.h"

namespace tide::storage {
class StorageEngine;
}

namespace tide::services {

struct PublishResult {
    qint64 targetId = 0;
    bool ok = false;
    int itemCount = 0;
    QStringList filesWritten;
    QString error;
};

// What a target can publish besides everything. Folder names carry their parents.
struct PublishSources {
    struct Item {
        qint64 id = 0;
        QString name;
    };
    QVector<Item> folders;
    QVector<Item> tags;
    QVector<Item> savedSearches;
};

// Pure formatters (tested directly and used by PublishService).
QByteArray renderRss2Feed(const storage::PublishTarget& target,
                          const QVector<storage::ExportArticle>& items, qint64 buildEpoch);
QByteArray renderJsonFeed11(const storage::PublishTarget& target,
                            const QVector<storage::ExportArticle>& items);
QByteArray renderStandaloneHtml(const storage::PublishTarget& target,
                                const QVector<storage::ExportArticle>& items, qint64 buildEpoch);
QByteArray renderEmbedWidgetHtml(const storage::PublishTarget& target,
                                 const QVector<storage::ExportArticle>& items);

class PublishService : public QObject, public IPostIngestSink {
    Q_OBJECT

public:
    explicit PublishService(storage::StorageEngine& engine, QObject* parent = nullptr);
    ~PublishService() override;

    void start();
    void stop();
    void setClock(std::function<qint64()> now) { now_ = std::move(now); }
    void setDebounceMs(int ms) { onChangeTimer_.setInterval(std::max(0, ms)); }

    QFuture<PublishSources> sources();

    static bool isSafeOutputDir(const QString& path, QString* error = nullptr);

    QFuture<QVector<storage::PublishTarget>> targets();
    QFuture<qint64> addTarget(const storage::PublishTarget& target);
    QFuture<bool> updateTarget(const storage::PublishTarget& target);
    QFuture<bool> removeTarget(qint64 targetId);

    QFuture<PublishResult> publishTarget(qint64 targetId);
    void publishDueTargets();

    // Triggers PublishTarget::Refresh::OnChange targets after ingest commits: those whose output
    // holds one of the committed articles, at most one debounce interval after the first commit.
    void articlesCommitted(const PostIngestEvent& event) override;
    // Posts changed outside a fetch, such as tagged, starred or read. Only tag and saved-search
    // targets can depend on that, and one of them may have just lost a post, so which posts
    // changed is not compared.
    void articlesEdited(const QVector<qint64>& articleIds);

signals:
    void published(const PublishResult& result);

private:
    void publishChanged();

    storage::StorageEngine& engine_;
    std::function<qint64()> now_;
    QTimer timer_;
    QTimer onChangeTimer_;
    QSet<qint64> changedIds_;  // Committed since the on-change targets were last checked.
    bool edited_ = false;      // articlesEdited() was called since then.
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

}  // namespace tide::services
