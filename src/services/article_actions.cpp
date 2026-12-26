#include "services/article_actions.h"

#include <QDateTime>
#include <QRegularExpression>

#include <algorithm>
#include <exception>
#include <utility>

#include "core/log.h"
#include "services/settings_store.h"
#include "storage/repositories/article_list_repository.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/statement.h"
#include "storage/repositories/tag_repository.h"
#include "storage/repositories/transaction.h"
#include "storage/storage_engine.h"

namespace tide::services {
namespace {

using storage::StorageContext;
using storage::StorageError;
using storage::StoragePriority;

struct Outcome {
    QString error;
    QVector<qint64> changed;
    QVector<qint64> readAt;
    bool newState = false;
};

QString messageOf(const std::optional<StorageError>& error) {
    return error ? error->message : QString();
}

// Empty when the command was dropped, which only happens at shutdown.
std::optional<Outcome> outcomeOf(QFuture<Outcome>& future) {
    if (future.resultCount() > 0) return future.result();
    try {
        future.waitForFinished();
    } catch (const std::exception& error) {
        return Outcome{QString::fromUtf8(error.what()), {}, {}, false};
    }
    return std::nullopt;
}

// Runs `body` in one transaction: it either all happened or nothing did.
template <typename Body>
Outcome transact(StorageContext& context, const char* name, Body body) {
    Outcome outcome;
    storage::Transaction transaction(context.db, name);
    if (auto failure = transaction.failure()) return Outcome{failure->message, {}, {}, false};
    if (auto failure = body(outcome)) return Outcome{failure->message, {}, {}, false};
    if (auto failure = transaction.commit()) return Outcome{failure->message, {}, {}, false};
    context.deltas.updated(outcome.changed);
    return outcome;
}

std::optional<StorageError> collectView(storage::Database& db, const Scope& scope,
                                        const storage::PageFilter& filter, QVector<qint64>* ids) {
    ArticleQuery query;
    query.scope = scope;
    query.limit = storage::kMaxPageLimit;
    while (true) {
        QVector<ArticleListItem> page;
        if (auto failure = storage::ArticleRepository(db).page(query, filter, &page)) {
            return failure;
        }
        for (const ArticleListItem& item : page) ids->append(item.id);
        if (page.size() < query.limit) return std::nullopt;
        query.cursor = KeysetCursor::forDate(page.last().publishedAt, page.last().id);
    }
}

// The single-statement UPDATE knows only the scope, the starred flag and Today's bound.
bool fitsSingleStatement(const Scope& scope, const storage::PageFilter& filter) {
    storage::PageFilter known;
    known.unreadOnly = filter.unreadOnly;
    known.starredOnly = filter.starredOnly;
    known.todayStart = filter.todayStart;
    return scope.kind != Scope::Kind::Search && filter == known;
}

QString cleanTagName(const QString& name) {
    return name.normalized(QString::NormalizationForm_KC).simplified();
}

}  // namespace

ArticleActions::ArticleActions(storage::StorageEngine& engine, const SettingsStore& settings,
                               QObject* parent)
    : QObject(parent), engine_(engine), settings_(settings),
      now_([] { return QDateTime::currentSecsSinceEpoch(); }) {
    expiry_.setSingleShot(true);
    connect(&expiry_, &QTimer::timeout, this, &ArticleActions::endUndo);
}

ArticleActions::~ArticleActions() = default;

void ArticleActions::markOpened(qint64 articleId) { markReadOnStorage({articleId}, true, false); }

void ArticleActions::markRead(const QVector<qint64>& articleIds, bool read) {
    if (!articleIds.isEmpty()) markReadOnStorage(articleIds, read, true);
}

void ArticleActions::markReadOnStorage(const QVector<qint64>& ids, bool read, bool announce) {
    // With collapsing off every copy has its own row, and reading one says nothing about the rest.
    const bool withDuplicates =
        read && settings_.value(QStringLiteral("reading.collapse_duplicates")).toBool()
        && settings_.value(QStringLiteral("reading.mark_duplicates_read")).toBool();
    const qint64 window =
        settings_.value(QStringLiteral("reading.duplicate_window_hours")).toLongLong() * 3600;
    engine_
        .submit(StoragePriority::Interactive,
                [ids, read, withDuplicates, window, now = now_()](StorageContext& context) {
                    return transact(context, "mark read", [&](Outcome& outcome) {
                        storage::ArticleListRepository list(context.db);
                        QVector<qint64> all = ids;
                        if (withDuplicates) {
                            if (auto failure = list.duplicatesOf(ids, window, &all)) {
                                return failure;
                            }
                        }
                        return list.setRead(all, read, now, &outcome.changed, &outcome.readAt);
                    });
                })
        .then(this, [this, read, announce](QFuture<Outcome> future) {
            std::optional<Outcome> outcome = outcomeOf(future);
            if (!outcome) return;
            if (!outcome->error.isEmpty()) return emit failed(outcome->error);
            if (outcome->changed.isEmpty()) return;
            emit readStateChanged(outcome->changed, read);
            offerUndo(Undo{read ? Undo::Kind::MarkedRead : Undo::Kind::MarkedUnread,
                           outcome->changed, outcome->readAt, announce});
        });
}

void ArticleActions::toggleRead(qint64 articleId) {
    engine_
        .submit(StoragePriority::Interactive,
                [articleId, now = now_()](StorageContext& context) {
                    return transact(context, "toggle read", [&](Outcome& outcome) {
                        storage::ArticleListRepository list(context.db);
                        outcome.newState = false;
                        auto failure = list.setRead({articleId}, false, now, &outcome.changed,
                                                    &outcome.readAt);
                        if (failure || !outcome.changed.isEmpty()) return failure;
                        outcome.newState = true;
                        return list.setRead({articleId}, true, now, &outcome.changed, nullptr);
                    });
                })
        .then(this, [this](QFuture<Outcome> future) {
            std::optional<Outcome> outcome = outcomeOf(future);
            if (!outcome) return;
            if (!outcome->error.isEmpty()) return emit failed(outcome->error);
            if (outcome->changed.isEmpty()) return;
            const bool read = outcome->newState;
            emit readStateChanged(outcome->changed, read);
            // A toggle is its own opposite, so it needs no toast.
            offerUndo(Undo{read ? Undo::Kind::MarkedRead : Undo::Kind::MarkedUnread,
                           outcome->changed, outcome->readAt, false});
        });
}

void ArticleActions::markScopeRead(const Scope& scope, const storage::PageFilter& filter) {
    engine_
        .submit(StoragePriority::Interactive,
                [scope, filter, now = now_()](StorageContext& context) {
                    return transact(context, "mark view read", [&](Outcome& outcome) {
                        if (fitsSingleStatement(scope, filter)) {
                            return storage::ArticleRepository(context.db)
                                .markRead(scope, filter, now, &outcome.changed);
                        }
                        storage::PageFilter unread = filter;
                        unread.unreadOnly = true;
                        QVector<qint64> ids;
                        if (auto failure = collectView(context.db, scope, unread, &ids)) {
                            return failure;
                        }
                        return storage::ArticleListRepository(context.db)
                            .setRead(ids, true, now, &outcome.changed, nullptr);
                    });
                })
        .then(this, [this](QFuture<Outcome> future) {
            std::optional<Outcome> outcome = outcomeOf(future);
            if (!outcome) return;
            if (!outcome->error.isEmpty()) return emit failed(outcome->error);
            if (outcome->changed.isEmpty()) return;
            emit readStateChanged(outcome->changed, true);
            offerUndo(Undo{Undo::Kind::MarkedRead, outcome->changed, {}, true});
        });
}

void ArticleActions::setStarred(qint64 articleId, bool starred) {
    engine_
        .submit(StoragePriority::Interactive,
                [articleId, starred](StorageContext& context) {
                    return transact(context, "star", [&](Outcome& outcome) {
                        outcome.changed = {articleId};
                        return storage::ArticleRepository(context.db)
                            .setStarred(articleId, starred);
                    });
                })
        .then(this, [this, articleId, starred](QFuture<Outcome> future) {
            const std::optional<Outcome> outcome = outcomeOf(future);
            if (!outcome) return;
            if (!outcome->error.isEmpty()) return emit failed(outcome->error);
            emit starChanged(articleId, starred);
        });
}

void ArticleActions::toggleStar(qint64 articleId) {
    engine_
        .submit(StoragePriority::Interactive,
                [articleId](StorageContext& context) {
                    return transact(
                        context, "toggle star",
                        [&](Outcome& outcome) -> std::optional<StorageError> {
                            storage::Statement statement(
                                context.db,
                                "UPDATE article SET is_starred = 1 - is_starred WHERE id = ?1 "
                                "RETURNING is_starred",
                                "article toggle star");
                            if (auto failure = statement.failure()) return failure;
                            if (auto failure = statement.bind(1, articleId)) return failure;
                            bool row = false;
                            if (auto failure = statement.step(&row)) return failure;
                            if (!row) return std::nullopt;
                            outcome.newState = statement.boolean(0);
                            outcome.changed = {articleId};
                            return statement.step(&row);
                        });
                })
        .then(this, [this, articleId](QFuture<Outcome> future) {
            const std::optional<Outcome> outcome = outcomeOf(future);
            if (!outcome) return;
            if (!outcome->error.isEmpty()) return emit failed(outcome->error);
            if (!outcome->changed.isEmpty()) emit starChanged(articleId, outcome->newState);
        });
}

void ArticleActions::setHidden(const QVector<qint64>& articleIds, bool hidden) {
    engine_
        .submit(StoragePriority::Interactive,
                [articleIds, hidden](StorageContext& context) {
                    return transact(context, "hide", [&](Outcome& outcome) {
                        return storage::ArticleListRepository(context.db)
                            .setHidden(articleIds, hidden, &outcome.changed);
                    });
                })
        .then(this, [this, hidden](QFuture<Outcome> future) {
            const std::optional<Outcome> outcome = outcomeOf(future);
            if (!outcome) return;
            if (!outcome->error.isEmpty()) return emit failed(outcome->error);
            if (outcome->changed.isEmpty()) return;
            offerUndo(Undo{hidden ? Undo::Kind::Hidden : Undo::Kind::Unhidden, outcome->changed,
                           {}, true});
        });
}

void ArticleActions::setTags(qint64 articleId, const QVector<qint64>& tagIds) {
    engine_
        .submit(StoragePriority::Interactive,
                [articleId, tagIds](StorageContext& context) {
                    context.deltas.feedsChanged();
                    return transact(
                        context, "set tags", [&](Outcome& outcome) -> std::optional<StorageError> {
                            storage::TagRepository tags(context.db);
                            QVector<Tag> current;
                            if (auto failure = tags.tagsForArticle(articleId, &current)) {
                                return failure;
                            }
                            for (const Tag& tag : std::as_const(current)) {
                                if (tagIds.contains(tag.id)) continue;
                                if (auto failure = tags.detach(articleId, tag.id)) return failure;
                            }
                            for (const qint64 tagId : tagIds) {
                                if (auto failure = tags.attach(articleId, tagId)) return failure;
                            }
                            outcome.changed = {articleId};
                            return std::nullopt;
                        });
                })
        .then(this, [this](QFuture<Outcome> future) {
            const std::optional<Outcome> outcome = outcomeOf(future);
            if (outcome && !outcome->error.isEmpty()) emit failed(outcome->error);
        });
}

void ArticleActions::addTag(const QVector<qint64>& articleIds, qint64 tagId) {
    engine_
        .submit(StoragePriority::Interactive,
                [articleIds, tagId](StorageContext& context) {
                    context.deltas.feedsChanged();
                    return transact(context, "add tag",
                                    [&](Outcome& outcome) -> std::optional<StorageError> {
                                        storage::TagRepository tags(context.db);
                                        for (const qint64 id : articleIds) {
                                            if (auto failure = tags.attach(id, tagId)) {
                                                return failure;
                                            }
                                        }
                                        outcome.changed = articleIds;
                                        return std::nullopt;
                                    });
                })
        .then(this, [this](QFuture<Outcome> future) {
            const std::optional<Outcome> outcome = outcomeOf(future);
            if (outcome && !outcome->error.isEmpty()) emit failed(outcome->error);
        });
}

void ArticleActions::addTagNamed(const QVector<qint64>& articleIds, const QString& name) {
    const QString clean = cleanTagName(name);
    if (clean.isEmpty()) return;
    engine_
        .submit(StoragePriority::Interactive,
                [articleIds, clean](StorageContext& context) {
                    context.deltas.feedsChanged();
                    return transact(
                        context, "create tag",
                        [&](Outcome& outcome) -> std::optional<StorageError> {
                            storage::TagRepository tags(context.db);
                            // SQLite's NOCASE folds ASCII only, so other scripts compare here.
                            QVector<Tag> all;
                            if (auto failure = tags.list(&all)) return failure;
                            const auto known =
                                std::find_if(all.cbegin(), all.cend(), [&](const Tag& tag) {
                                    return tag.name.compare(clean, Qt::CaseInsensitive) == 0;
                                });
                            qint64 id = known == all.cend() ? 0 : known->id;
                            if (id == 0) {
                                if (auto failure = tags.insert(clean, {}, &id)) return failure;
                            }
                            for (const qint64 articleId : articleIds) {
                                if (auto failure = tags.attach(articleId, id)) return failure;
                            }
                            outcome.changed = articleIds;
                            return std::nullopt;
                        });
                })
        .then(this, [this](QFuture<Outcome> future) {
            const std::optional<Outcome> outcome = outcomeOf(future);
            if (outcome && !outcome->error.isEmpty()) emit failed(outcome->error);
        });
}

void ArticleActions::removeTag(const QVector<qint64>& articleIds, qint64 tagId) {
    engine_
        .submit(StoragePriority::Interactive,
                [articleIds, tagId](StorageContext& context) {
                    context.deltas.feedsChanged();
                    return transact(context, "remove tag",
                                    [&](Outcome& outcome) -> std::optional<StorageError> {
                                        storage::TagRepository tags(context.db);
                                        for (const qint64 id : articleIds) {
                                            if (auto failure = tags.detach(id, tagId)) {
                                                return failure;
                                            }
                                        }
                                        outcome.changed = articleIds;
                                        return std::nullopt;
                                    });
                })
        .then(this, [this](QFuture<Outcome> future) {
            const std::optional<Outcome> outcome = outcomeOf(future);
            if (outcome && !outcome->error.isEmpty()) emit failed(outcome->error);
        });
}

void ArticleActions::offerUndo(Undo undo) {
    // Opening the next article must not take away a "mark all read" undo whose toast is showing.
    if (!undo.announced && pending_ && pending_->announced) return;

    const bool hadUndo = pending_.has_value();
    if (hadUndo && pending_->announced) emit undoEnded();
    pending_ = std::move(undo);
    expiry_.start(undoWindowMs_);
    if (!hadUndo) emit canUndoChanged(true);
    if (pending_->announced) {
        emit undoAvailable(undoText(*pending_), static_cast<int>(pending_->ids.size()),
                           undoWindowMs_);
    }
}

void ArticleActions::endUndo() {
    if (!pending_) return;
    const bool announced = pending_->announced;
    pending_.reset();
    expiry_.stop();
    if (announced) emit undoEnded();
    emit canUndoChanged(false);
}

void ArticleActions::undo() {
    if (!pending_) return;
    const Undo undo = *pending_;
    endUndo();

    engine_
        .submit(StoragePriority::Interactive,
                [undo](StorageContext& context) {
                    storage::ArticleListRepository list(context.db);
                    Outcome outcome;
                    outcome.changed = undo.ids;
                    switch (undo.kind) {
                    case Undo::Kind::MarkedRead: {
                        // Rows deleted meanwhile are skipped by the UPDATE. The repository runs
                        // its own transaction.
                        storage::UndoReport report;
                        outcome.error = messageOf(storage::ArticleRepository(context.db)
                                                      .undoMarkRead(undo.ids, &report));
                        if (report.restored != undo.ids.size() && outcome.error.isEmpty()) {
                            core::Logger::get("ui")->info("undo restored {} of {} articles",
                                                          report.restored, undo.ids.size());
                        }
                        if (outcome.error.isEmpty()) context.deltas.updated(undo.ids);
                        return outcome;
                    }
                    case Undo::Kind::MarkedUnread:
                        return transact(context, "undo mark unread", [&](Outcome& result) {
                            result.changed = undo.ids;
                            return list.restoreRead(undo.ids, undo.readAt);
                        });
                    case Undo::Kind::Hidden:
                    case Undo::Kind::Unhidden:
                        return transact(context, "undo hide", [&](Outcome& result) {
                            return list.setHidden(undo.ids, undo.kind == Undo::Kind::Unhidden,
                                                  &result.changed);
                        });
                    }
                    return outcome;
                })
        .then(this, [this, kind = undo.kind](QFuture<Outcome> future) {
            const std::optional<Outcome> outcome = outcomeOf(future);
            if (!outcome) return;
            if (!outcome->error.isEmpty()) return emit failed(outcome->error);
            if (kind == Undo::Kind::MarkedRead) emit readStateChanged(outcome->changed, false);
            if (kind == Undo::Kind::MarkedUnread) emit readStateChanged(outcome->changed, true);
        });
}

QString ArticleActions::undoText(const Undo& undo) const {
    const int count = static_cast<int>(undo.ids.size());
    switch (undo.kind) {
    case Undo::Kind::MarkedRead:
        return count == 1 ? tr("Marked 1 article as read")
                          : tr("Marked %1 articles as read").arg(count);
    case Undo::Kind::MarkedUnread:
        return count == 1 ? tr("Marked 1 article as unread")
                          : tr("Marked %1 articles as unread").arg(count);
    case Undo::Kind::Hidden:
        return count == 1 ? tr("Hid 1 article") : tr("Hid %1 articles").arg(count);
    case Undo::Kind::Unhidden:
        return count == 1 ? tr("Showed 1 article again")
                          : tr("Showed %1 articles again").arg(count);
    }
    return {};
}

}  // namespace tide::services
