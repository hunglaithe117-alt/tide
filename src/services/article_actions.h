// The only way UI code changes an article's read, starred, hidden or tag state.
//
// Every call returns at once. The write runs on the storage thread, whose signals
// (articlesChanged) then patch the views. Mark-read and hide can be undone for ten seconds.
#pragma once

#include <QObject>
#include <QString>
#include <QTimer>
#include <QVector>

#include <functional>
#include <optional>

#include "core/types.h"
#include "storage/repositories/query_builder.h"

namespace tide::storage {
class StorageEngine;
}

namespace tide::services {

class SettingsStore;

class ArticleActions : public QObject {
    Q_OBJECT

public:
    // How long an action can be undone.
    static constexpr int kUndoWindowMs = 10'000;

    // Both references must outlive the object.
    ArticleActions(storage::StorageEngine& engine, const SettingsStore& settings,
                   QObject* parent = nullptr);
    ~ArticleActions() override;

    // The user opened an article: marks it read. Opening does not announce an undo toast, and it
    // keeps a "mark all read" undo that is still running.
    void markOpened(qint64 articleId);

    // An explicit command on these articles. With `reading.collapse_duplicates` and
    // `reading.mark_duplicates_read` on, marking read includes their duplicates.
    void markRead(const QVector<qint64>& articleIds, bool read = true);
    // Flips the state stored now, so it works without knowing it.
    void toggleRead(qint64 articleId);

    // Marks everything the view shows, loaded or not. `filter` narrows the scope exactly as in a
    // page query, search included.
    void markScopeRead(const Scope& scope, const storage::PageFilter& filter = {});

    void setStarred(qint64 articleId, bool starred);
    void toggleStar(qint64 articleId);
    void setHidden(const QVector<qint64>& articleIds, bool hidden);

    // Replaces the article's tags.
    void setTags(qint64 articleId, const QVector<qint64>& tagIds);
    void addTag(const QVector<qint64>& articleIds, qint64 tagId);
    // Creates the tag when no tag has this name (ignoring case), then adds it.
    void addTagNamed(const QVector<qint64>& articleIds, const QString& name);
    void removeTag(const QVector<qint64>& articleIds, qint64 tagId);

    bool canUndo() const { return pending_.has_value(); }

    // Replaces the clock and shortens the undo window, for tests.
    void setClock(std::function<qint64()> now) { now_ = std::move(now); }
    void setUndoWindow(int milliseconds) { undoWindowMs_ = milliseconds; }

public slots:
    // Restores exactly the articles the last undoable action changed.
    void undo();

signals:
    // Show a toast with an Undo button. Emitted once per undoable action, after it is stored.
    void undoAvailable(const QString& text, int count, int msLeft);
    // The offer ended: it expired, was used, or was replaced by a newer action.
    void undoEnded();
    // For enabling the Undo menu command, which also covers opened articles.
    void canUndoChanged(bool available);

    // After the write, with the articles whose state really changed.
    void readStateChanged(const QVector<qint64>& articleIds, bool read);
    void starChanged(qint64 articleId, bool starred);
    void failed(const QString& message);

private:
    struct Undo {
        enum class Kind { MarkedRead, MarkedUnread, Hidden, Unhidden };

        Kind kind = Kind::MarkedRead;
        QVector<qint64> ids;
        QVector<qint64> readAt;  // MarkedUnread only: when each one had been read.
        bool announced = false;
    };

    void offerUndo(Undo undo);
    void endUndo();
    void markReadOnStorage(const QVector<qint64>& ids, bool read, bool announce);
    QString undoText(const Undo& undo) const;

    storage::StorageEngine& engine_;
    const SettingsStore& settings_;
    std::function<qint64()> now_;
    int undoWindowMs_ = kUndoWindowMs;
    std::optional<Undo> pending_;
    QTimer expiry_;
};

}  // namespace tide::services
