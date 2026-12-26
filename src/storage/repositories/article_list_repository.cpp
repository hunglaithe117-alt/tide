#include "storage/repositories/article_list_repository.h"

#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <tuple>

#include "storage/repositories/article_repository.h"
#include "storage/repositories/statement.h"

namespace tide::storage {
namespace {

QString placeholders(qsizetype count, int firstIndex) {
    QStringList list;
    list.reserve(count);
    for (qsizetype i = 0; i < count; ++i) list << QStringLiteral("?%1").arg(firstIndex + i);
    return list.join(QStringLiteral(", "));
}

// Runs `sql` (with %1 for the IN list) over `ids` in blocks and calls `row` for every result row.
// Parameters below `firstIndex` are bound by `bindRest`.
template <typename BindRest, typename Row>
std::optional<StorageError> forIds(Database& db, const QVector<qint64>& ids, const QString& sql,
                                   int firstIndex, const char* context, BindRest bindRest,
                                   Row row) {
    for (qsizetype start = 0; start < ids.size(); start += kUndoChunkSize) {
        const qsizetype size = std::min<qsizetype>(kUndoChunkSize, ids.size() - start);
        Statement statement(db, sql.arg(placeholders(size, firstIndex)), context);
        if (auto failure = statement.failure()) return failure;
        if (auto failure = bindRest(statement)) return failure;
        for (qsizetype i = 0; i < size; ++i) {
            if (auto failure =
                    statement.bind(firstIndex + static_cast<int>(i), ids.at(start + i))) {
                return failure;
            }
        }
        while (true) {
            bool hasRow = false;
            if (auto failure = statement.step(&hasRow)) return failure;
            if (!hasRow) break;
            row(statement);
        }
    }
    return std::nullopt;
}

std::optional<StorageError> bindNothing(Statement&) { return std::nullopt; }

QString attribute(const QString& tag, const QString& name) {
    const QRegularExpression pattern(
        QStringLiteral("\\s%1\\s*=\\s*(?:\"([^\"]*)\"|'([^']*)')").arg(name),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch match = pattern.match(tag);
    if (!match.hasMatch()) return {};
    QString value = match.captured(match.lastCapturedIndex());
    return value.replace(QLatin1String("&amp;"), QLatin1String("&")).trimmed();
}

}  // namespace

DuplicateGroups groupDuplicates(QVector<DuplicateKey> articles, qint64 windowSeconds) {
    std::sort(articles.begin(), articles.end(), [](const DuplicateKey& a, const DuplicateKey& b) {
        return std::tie(a.hash, a.publishedAt, a.feedId, a.id)
             < std::tie(b.hash, b.publishedAt, b.feedId, b.id);
    });

    // A story is grouped only when two feeds carry it, so one feed's own reposts stay apart. Once
    // it is, every copy inside the window joins, whichever feed it came from. Oldest first, so an
    // article past one group's window is past it for all that follow.
    struct Group {
        const DuplicateKey* primary = nullptr;
        QVector<const DuplicateKey*> copies;
        bool severalFeeds = false;
    };
    DuplicateGroups result;
    Group group;
    const auto store = [&result, &group] {
        if (!group.severalFeeds) return;
        const qint64 primary = group.primary->id;
        result.primaryOf.insert(primary, primary);
        result.count.insert(primary, static_cast<int>(group.copies.size()));
        for (const DuplicateKey* copy : std::as_const(group.copies)) {
            result.primaryOf.insert(copy->id, primary);
        }
    };
    for (const DuplicateKey& article : std::as_const(articles)) {
        if (group.primary != nullptr && group.primary->hash == article.hash
            && article.publishedAt - group.primary->publishedAt <= windowSeconds) {
            group.copies.append(&article);
            group.severalFeeds = group.severalFeeds || article.feedId != group.primary->feedId;
            continue;
        }
        store();
        group = Group{&article, {}, false};
    }
    store();
    return result;
}

QString firstImageUrl(const QString& html) {
    qsizetype from = 0;
    while (true) {
        const qsizetype start = html.indexOf(QLatin1String("<img"), from, Qt::CaseInsensitive);
        if (start < 0) return {};
        const qsizetype end = html.indexOf(QLatin1Char('>'), start);
        const QString tag = html.mid(start, end < 0 ? 4096 : end - start);
        from = start + 4;

        const auto isTiny = [&tag](const QString& name) {
            bool ok = false;
            const int size = attribute(tag, name).toInt(&ok);
            return ok && size <= 2;
        };
        if (isTiny(QStringLiteral("width")) || isTiny(QStringLiteral("height"))) continue;
        const QString source = attribute(tag, QStringLiteral("src"));
        if (source.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)
            || source.startsWith(QLatin1String("http://"), Qt::CaseInsensitive)) {
            return source;
        }
    }
}

ArticleListRepository::ArticleListRepository(Database& db) : db_(db) {}

std::optional<StorageError> ArticleListRepository::sameHash(const tide::Scope& scope,
                                                            const PageFilter& filter,
                                                            const QStringList& hashes,
                                                            QVector<tide::ArticleListItem>* out) {
    ArticleRepository articles(db_);
    for (qsizetype start = 0; start < hashes.size(); start += kMaxPageLimit) {
        PageFilter narrowed = filter;
        narrowed.hashes = hashes.mid(start, kMaxPageLimit);
        tide::ArticleQuery query;
        query.scope = scope;
        query.limit = kMaxPageLimit;
        while (true) {
            QVector<tide::ArticleListItem> page;
            if (auto failure = articles.page(query, narrowed, &page)) return failure;
            out->append(page);
            if (page.size() < query.limit) break;
            query.cursor = KeysetCursor::forDate(page.last().publishedAt, page.last().id);
        }
    }
    return std::nullopt;
}

std::optional<StorageError> ArticleListRepository::previewImages(const QVector<qint64>& ids,
                                                                 QHash<qint64, QString>* out) {
    // Only the part of the body around the first image leaves SQLite.
    if (auto failure = forIds(
            db_, ids,
            QStringLiteral("SELECT id, substr(content_html, instr(content_html, '<img'), 8192) "
                           "FROM article WHERE id IN (%1) AND instr(content_html, '<img') > 0"),
            1, "article preview images", bindNothing, [&](const Statement& row) {
                const QString url = firstImageUrl(row.text(1));
                if (!url.isEmpty()) out->insert(row.integer64(0), url);
            })) {
        return failure;
    }
    return forIds(db_, ids,
                  QStringLiteral("SELECT article_id, url FROM enclosure WHERE article_id IN (%1) "
                                 "AND mime LIKE 'image/%' ORDER BY id"),
                  1, "article image enclosures", bindNothing, [&](const Statement& row) {
                      const qint64 id = row.integer64(0);
                      if (!out->contains(id)) out->insert(id, row.text(1));
                  });
}

std::optional<StorageError> ArticleListRepository::setRead(const QVector<qint64>& ids, bool read,
                                                           qint64 now, QVector<qint64>* changed,
                                                           QVector<qint64>* readAt) {
    if (read) {
        return forIds(
            db_, ids,
            QStringLiteral("UPDATE article SET is_read = 1, read_at = ?1 "
                           "WHERE is_read = 0 AND id IN (%1) RETURNING id"),
            2, "article mark read", [now](Statement& s) { return s.bind(1, now); },
            [&](const Statement& row) { changed->append(row.integer64(0)); });
    }
    if (auto failure = forIds(
            db_, ids,
            QStringLiteral("SELECT id, read_at FROM article WHERE is_read = 1 AND id IN (%1)"), 1,
            "article read times", bindNothing, [&](const Statement& row) {
                changed->append(row.integer64(0));
                if (readAt) readAt->append(row.integer64(1));
            })) {
        return failure;
    }
    return forIds(
        db_, *changed,
        QStringLiteral("UPDATE article SET is_read = 0, read_at = NULL WHERE id IN (%1)"), 1,
        "article mark unread", bindNothing, [](const Statement&) {});
}

std::optional<StorageError> ArticleListRepository::restoreRead(const QVector<qint64>& ids,
                                                               const QVector<qint64>& readAt) {
    ArticleRepository articles(db_);
    for (qsizetype i = 0; i < ids.size(); ++i) {
        if (auto failure = articles.setRead(ids.at(i), true, readAt.value(i))) return failure;
    }
    return std::nullopt;
}

std::optional<StorageError> ArticleListRepository::setHidden(const QVector<qint64>& ids,
                                                             bool hidden,
                                                             QVector<qint64>* changed) {
    return forIds(
        db_, ids,
        QStringLiteral("UPDATE article SET is_hidden = ?1 "
                       "WHERE is_hidden <> ?1 AND id IN (%1) RETURNING id"),
        2, "article set hidden", [hidden](Statement& s) { return s.bind(1, hidden); },
        [&](const Statement& row) { changed->append(row.integer64(0)); });
}

std::optional<StorageError> ArticleListRepository::duplicatesOf(const QVector<qint64>& ids,
                                                                qint64 windowSeconds,
                                                                QVector<qint64>* out) {
    QVector<DuplicateKey> articles;
    if (auto failure = forIds(
            db_, ids,
            QStringLiteral("SELECT id, feed_id, hash, published_at FROM article "
                           "WHERE is_hidden = 0 AND hash IN "
                           "(SELECT hash FROM article WHERE id IN (%1))"),
            1, "article duplicates", bindNothing, [&](const Statement& row) {
                articles.append(DuplicateKey{row.integer64(0), row.integer64(1), row.text(2),
                                             row.integer64(3)});
            })) {
        return failure;
    }
    // Two blocks of ids can name the same hash.
    std::sort(articles.begin(), articles.end(),
              [](const DuplicateKey& a, const DuplicateKey& b) { return a.id < b.id; });
    articles.erase(std::unique(articles.begin(), articles.end(),
                               [](const DuplicateKey& a, const DuplicateKey& b) {
                                   return a.id == b.id;
                               }),
                   articles.end());

    const DuplicateGroups groups = groupDuplicates(articles, windowSeconds);
    const QSet<qint64> asked(ids.begin(), ids.end());
    QSet<qint64> primaries;
    for (const qint64 id : ids) {
        const auto primary = groups.primaryOf.constFind(id);
        if (primary != groups.primaryOf.constEnd()) primaries.insert(*primary);
    }
    for (auto it = groups.primaryOf.constBegin(); it != groups.primaryOf.constEnd(); ++it) {
        if (primaries.contains(it.value()) && !asked.contains(it.key())) out->append(it.key());
    }
    return std::nullopt;
}

}  // namespace tide::storage
