#include "ui/list/article_list_model.h"

#include <QDateTime>
#include <QLocale>
#include <QMap>
#include <QSet>

#include <algorithm>
#include <exception>
#include <utility>

#include "core/log.h"
#include "storage/repositories/article_list_repository.h"
#include "storage/repositories/article_repository.h"
#include "storage/storage_engine.h"

namespace tide::ui {
namespace {

using storage::StorageContext;
using storage::StorageError;
using storage::StoragePriority;

constexpr int kDayCheckMs = 60'000;
// Beyond this many changed articles that are not loaded, only the loaded ones are updated: a
// bulk change is almost always "mark all read", which adds nothing to a view.
constexpr qsizetype kMaxLookups = 2000;

QVector<storage::DuplicateKey> duplicateKeys(const QVector<ArticleListItem>& items) {
    QVector<storage::DuplicateKey> keys;
    keys.reserve(items.size());
    for (const ArticleListItem& item : items) {
        keys.append({item.id, item.feedId, item.hash, item.publishedAt});
    }
    return keys;
}

QStringList hashesOf(const QVector<ArticleListItem>& items) {
    QSet<QString> hashes;
    for (const ArticleListItem& item : items) hashes.insert(item.hash);
    return {hashes.cbegin(), hashes.cend()};
}

std::optional<StorageError> itemsById(storage::Database& db, const Scope& scope,
                                      const storage::PageFilter& filter,
                                      const QVector<qint64>& ids, QVector<ArticleListItem>* out) {
    for (qsizetype start = 0; start < ids.size(); start += storage::kMaxPageLimit) {
        storage::PageFilter narrowed = filter;
        narrowed.ids = ids.mid(start, storage::kMaxPageLimit);
        ArticleQuery query;
        query.scope = scope;
        query.limit = storage::kMaxPageLimit;
        if (auto failure = storage::ArticleRepository(db).page(query, narrowed, out)) {
            return failure;
        }
    }
    return std::nullopt;
}

template <typename T>
std::optional<T> resultOf(QFuture<T>& future) {
    if (future.resultCount() > 0) return future.result();
    try {
        future.waitForFinished();
    } catch (const std::exception& error) {
        core::Logger::get("ui")->error("article list: {}", error.what());
        T failed;
        failed.error = QString::fromUtf8(error.what());
        return failed;
    }
    return std::nullopt;
}

struct ItemsResult {
    QVector<ArticleListItem> items;
    QString error;
};

struct ImagesResult {
    QHash<qint64, QString> urls;
    QString error;
};

qint64 startOfDay(qint64 now, const QTimeZone& zone) {
    return QDateTime::fromSecsSinceEpoch(now, zone).date().startOfDay(zone).toSecsSinceEpoch();
}

}  // namespace

struct ArticleListModel::PageResult {
    QVector<ArticleListItem> items;
    std::optional<KeysetCursor> cursor;
    bool hasMore = false;
    QString error;
};

struct ArticleListModel::MatchResult {
    QVector<ArticleListItem> items;    // The asked articles that are in the view.
    QVector<ArticleListItem> related;  // Everything sharing a hash with them.
    storage::DuplicateGroups groups;
    QString error;
};

ArticleListModel::ArticleListModel(storage::StorageEngine& engine, QObject* parent)
    : QAbstractListModel(parent), engine_(engine),
      generation_(std::make_shared<std::atomic<quint64>>(0)),
      now_([] { return QDateTime::currentSecsSinceEpoch(); }),
      zone_(QTimeZone::systemTimeZone()) {
    if (storage::StorageSignals* changes = engine_.storageSignals()) {
        connect(changes, &storage::StorageSignals::articlesInserted, this,
                &ArticleListModel::onInserted);
        connect(changes, &storage::StorageSignals::articlesChanged, this,
                &ArticleListModel::onChanged);
        connect(changes, &storage::StorageSignals::articlesRemoved, this,
                &ArticleListModel::onRemoved);
    }
    dayTimer_.setInterval(kDayCheckMs);
    connect(&dayTimer_, &QTimer::timeout, this, [this] {
        const QTimeZone zone = fixedZone_ ? zone_ : QTimeZone::systemTimeZone();
        if (zone == zone_ && startOfDay(now_(), zone_) == today_) return;
        zone_ = zone;
        regroup();
    });
    dayTimer_.start();
}

ArticleListModel::~ArticleListModel() { ++*generation_; }

void ArticleListModel::setClock(std::function<qint64()> now, const QTimeZone& zone) {
    now_ = std::move(now);
    zone_ = zone;
    fixedZone_ = true;
}

void ArticleListModel::setQuery(const ListQuery& query) {
    query_ = query;
    reload();
}

ListQuery ArticleListModel::effectiveQuery() const {
    ListQuery query = query_;
    query.filter.todayStart = startOfDay(now_(), zone_);
    return query;
}

bool ArticleListModel::collapses() const {
    // Articles of one feed are never grouped.
    return query_.collapseDuplicates && isDated() && query_.scope.kind != Scope::Kind::Feed
        && query_.filter.feedId == 0;
}

void ArticleListModel::reload() {
    ++*generation_;
    today_ = startOfDay(now_(), zone_);
    beginResetModel();
    rows_.clear();
    rowById_.clear();
    cursor_.reset();
    hasMore_ = false;
    loadingMore_ = false;
    endResetModel();
    setState(State::Loading);
    load(true);
}

void ArticleListModel::load(bool firstPage) {
    const ListQuery query = effectiveQuery();
    const quint64 generation = *generation_;
    engine_
        .submit(
            StoragePriority::Interactive,
            [query, cursor = cursor_, collapse = collapses(), generation,
             latest = generation_](StorageContext& context) {
                PageResult result;
                result.cursor = cursor;
                ArticleQuery page;
                page.scope = query.scope;
                page.sort = query.sort;
                page.limit = kPageSize;
                // A page of nothing but collapsed copies would look like the end of the list.
                do {
                    // The user has already asked for something else.
                    if (latest->load() != generation) return result;
                    page.cursor = result.cursor;
                    QVector<ArticleListItem> items;
                    if (auto failure = storage::ArticleRepository(context.db)
                                           .page(page, query.filter, &items)) {
                        result.error = failure->message;
                        return result;
                    }
                    result.hasMore = items.size() == page.limit;
                    if (items.isEmpty()) break;
                    const ArticleListItem& last = items.last();
                    result.cursor = query.sort == SortOrder::RelevanceAsc
                                      ? KeysetCursor::forRank(last.searchRank, last.id)
                                      : KeysetCursor::forDate(last.publishedAt, last.id);
                    if (!collapse) {
                        result.items = items;
                        break;
                    }
                    QVector<ArticleListItem> related;
                    if (auto failure = storage::ArticleListRepository(context.db)
                                           .sameHash(query.scope, query.filter, hashesOf(items),
                                                     &related)) {
                        result.error = failure->message;
                        return result;
                    }
                    const storage::DuplicateGroups groups = storage::groupDuplicates(
                        duplicateKeys(related), qint64{query.duplicateWindowHours} * 3600);
                    for (ArticleListItem& item : items) {
                        if (groups.primaryOf.value(item.id, item.id) != item.id) continue;
                        item.duplicateCount = groups.count.value(item.id);
                        result.items.append(std::move(item));
                    }
                } while (result.items.isEmpty() && result.hasMore);
                return result;
            })
        .then(this, [this, generation, firstPage](QFuture<PageResult> future) {
            if (generation != *generation_) return;
            if (const auto page = resultOf(future)) onPage(*page, firstPage);
        });
}

void ArticleListModel::onPage(const PageResult& page, bool firstPage) {
    loadingMore_ = false;
    if (!page.error.isEmpty()) {
        core::Logger::get("ui")->error("article page: {}", page.error.toStdString());
        // A failed later page leaves what is there and stops asking.
        hasMore_ = false;
        if (firstPage) setState(State::Failed, page.error);
        return;
    }
    cursor_ = page.cursor;
    hasMore_ = page.hasMore;

    std::vector<ListRow> added;
    added.reserve(static_cast<std::size_t>(page.items.size()) + 8);
    QVector<qint64> ids;
    std::optional<qint64> lastKey;
    if (!rows_.empty()) {
        const int header = headerRowFor(static_cast<int>(rows_.size()) - 1);
        lastKey = std::get<DateHeaderRow>(row(header)).group.key;
    }
    for (const ArticleListItem& item : page.items) {
        // It arrived as a change while the page was on its way.
        if (rowById_.contains(item.id)) continue;
        const DateGroup group = groupOf(item);
        if (group.key != lastKey) {
            added.emplace_back(DateHeaderRow{group});
            lastKey = group.key;
        }
        added.emplace_back(ArticleRow{item, {}, false, false});
        ids.append(item.id);
    }
    if (!added.empty()) {
        const int first = static_cast<int>(rows_.size());
        beginInsertRows({}, first, first + static_cast<int>(added.size()) - 1);
        std::move(added.begin(), added.end(), std::back_inserter(rows_));
        rebuildIndex(first);
        endInsertRows();
        requestImages(ids);
    }
    if (firstPage) setState(State::Ready);
    emit pageLoaded();
}

const ArticleRow* ArticleListModel::articleAt(int index) const {
    if (index < 0 || index >= static_cast<int>(rows_.size())) return nullptr;
    return std::get_if<ArticleRow>(&row(index));
}

int ArticleListModel::headerRowFor(int index) const {
    for (int i = std::min(index, static_cast<int>(rows_.size()) - 1); i >= 0; --i) {
        if (std::holds_alternative<DateHeaderRow>(row(i))) return i;
    }
    return -1;
}

int ArticleListModel::nextArticle(int from, int step) const {
    for (int i = from + step; i >= 0 && i < static_cast<int>(rows_.size()); i += step) {
        if (articleAt(i)) return i;
    }
    return -1;
}

bool ArticleListModel::sortsBefore(const ArticleListItem& a, const ArticleListItem& b) const {
    if (query_.sort == SortOrder::RelevanceAsc) {
        return a.searchRank != b.searchRank ? a.searchRank < b.searchRank : a.id > b.id;
    }
    const bool newer =
        a.publishedAt != b.publishedAt ? a.publishedAt > b.publishedAt : a.id > b.id;
    return query_.sort == SortOrder::PublishedAsc ? !newer && a.id != b.id : newer;
}

DateGroup ArticleListModel::groupOf(const ArticleListItem& item) const {
    if (!isDated()) return {0, tr("Best matches")};
    return dateGroupFor(item.publishedAt, now_(), zone_);
}

void ArticleListModel::rebuildIndex(int from) {
    if (from == 0) rowById_.clear();
    for (int i = from; i < static_cast<int>(rows_.size()); ++i) {
        if (const ArticleRow* article = articleAt(i)) rowById_.insert(article->item.id, i);
    }
}

void ArticleListModel::setState(State state, const QString& error) {
    state_ = state;
    error_ = error;
    emit stateChanged();
}

// ---- Changes in the database ----

void ArticleListModel::onInserted(const QVector<qint64>& ids) {
    if (state_ == State::Ready) findMatches(ids, {});
}

void ArticleListModel::onChanged(const QVector<qint64>& ids) {
    if (state_ != State::Ready) return;
    QVector<qint64> loaded;
    QVector<qint64> others;
    for (const qint64 id : ids) (rowById_.contains(id) ? loaded : others).append(id);
    if (!loaded.isEmpty()) refresh(loaded);
    if (!others.isEmpty() && others.size() <= kMaxLookups) findMatches(others, {});
}

void ArticleListModel::onRemoved(const QVector<qint64>& ids) {
    if (state_ != State::Ready) return;
    QVector<int> rows;
    QStringList orphans;
    for (const qint64 id : ids) {
        const int index = rowOf(id);
        if (index < 0) continue;
        rows.append(index);
        const ArticleRow* article = articleAt(index);
        // Its copies were represented by this row and need one of their own.
        if (article->item.duplicateCount > 0) orphans.append(article->item.hash);
    }
    if (rows.isEmpty()) return;
    emit aboutToPatch();
    removeModelRows(rows);
    emit patched();
    if (!orphans.isEmpty()) findMatches({}, orphans);
}

void ArticleListModel::findMatches(const QVector<qint64>& ids, const QStringList& hashes) {
    const ListQuery query = effectiveQuery();
    const quint64 generation = *generation_;
    engine_
        .submit(StoragePriority::Interactive,
                [query, ids, hashes, collapse = collapses()](StorageContext& context) {
                    MatchResult result;
                    auto failure =
                        itemsById(context.db, query.scope, query.filter, ids, &result.items);
                    QStringList wanted = hashes;
                    if (!failure && collapse) {
                        wanted += hashesOf(result.items);
                        failure = storage::ArticleListRepository(context.db)
                                      .sameHash(query.scope, query.filter, wanted,
                                                &result.related);
                        result.groups = storage::groupDuplicates(
                            duplicateKeys(result.related),
                            qint64{query.duplicateWindowHours} * 3600);
                    }
                    if (failure) result.error = failure->message;
                    return result;
                })
        .then(this, [this, generation](QFuture<MatchResult> future) {
            if (generation != *generation_) return;
            const auto matches = resultOf(future);
            if (matches && matches->error.isEmpty()) applyMatches(*matches);
        });
}

void ArticleListModel::applyMatches(const MatchResult& matches) {
    QVector<ArticleListItem> fresh;
    QVector<int> recounted;

    // What each group looks like now: the article standing for it, and which of its members the
    // list already shows. A shown member keeps its place even when an older copy turned up.
    QHash<qint64, qint64> shownFor;
    for (const ArticleListItem& item : matches.related) {
        const auto primary = matches.groups.primaryOf.constFind(item.id);
        if (primary == matches.groups.primaryOf.constEnd()) continue;
        const ArticleRow* article = articleAt(rowOf(item.id));
        if (article && !article->isDuplicate) shownFor.insert(*primary, item.id);
    }
    QSet<qint64> handled;
    const auto consider = [&](const ArticleListItem& item) {
        if (handled.contains(item.id)) return;
        const auto primary = matches.groups.primaryOf.constFind(item.id);
        if (primary == matches.groups.primaryOf.constEnd()) {
            handled.insert(item.id);
            if (!rowById_.contains(item.id)) fresh.append(item);
            return;
        }
        if (handled.contains(*primary)) return;
        handled.insert(*primary);
        const int count = matches.groups.count.value(*primary);
        const auto shown = shownFor.constFind(*primary);
        if (shown != shownFor.constEnd()) {
            const int index = rowOf(*shown);
            auto& article = std::get<ArticleRow>(rows_[static_cast<std::size_t>(index)]);
            if (article.item.duplicateCount != count) {
                article.item.duplicateCount = count;
                recounted.append(index);
            }
            return;
        }
        if (item.id == *primary) {
            fresh.append(item);
            fresh.last().duplicateCount = count;
            return;
        }
        for (const ArticleListItem& candidate : matches.related) {
            if (candidate.id != *primary) continue;
            fresh.append(candidate);
            fresh.last().duplicateCount = count;
            return;
        }
    };
    for (const ArticleListItem& item : matches.related) consider(item);
    for (const ArticleListItem& item : matches.items) consider(item);

    emitChanged(recounted, {DuplicateCountRole});
    if (fresh.isEmpty()) return;
    emit aboutToPatch();
    insertItems(std::move(fresh));
    emit patched();
}

void ArticleListModel::insertItems(QVector<ArticleListItem> items) {
    // An article below the last page read is left for that page.
    if (hasMore_ && cursor_) {
        ArticleListItem last;
        last.id = cursor_->id;
        last.publishedAt = cursor_->publishedAt;
        last.searchRank = cursor_->rank;
        items.erase(std::remove_if(items.begin(), items.end(),
                                   [&](const ArticleListItem& item) {
                                       return !sortsBefore(item, last);
                                   }),
                    items.end());
    }
    std::sort(items.begin(), items.end(),
              [this](const ArticleListItem& a, const ArticleListItem& b) {
                  return sortsBefore(a, b);
              });

    const auto positionOf = [this](const ArticleListItem& item) {
        // Headings and copies have no order of their own, so this looks at the articles only.
        int low = 0;
        int high = static_cast<int>(rows_.size());
        while (low < high) {
            const int middle = low + (high - low) / 2;
            int probe = middle;
            while (probe < high && (!articleAt(probe) || articleAt(probe)->isDuplicate)) ++probe;
            if (probe == high || sortsBefore(item, articleAt(probe)->item)) high = middle;
            else low = probe + 1;
        }
        // Step over copies that belong to the article above, and over a heading.
        while (low < static_cast<int>(rows_.size())
               && (!articleAt(low) || articleAt(low)->isDuplicate)) {
            ++low;
        }
        return low;
    };
    const auto keyAt = [this](int index) -> std::optional<qint64> {
        const int header = headerRowFor(index);
        if (header < 0) return std::nullopt;
        return std::get<DateHeaderRow>(row(header)).group.key;
    };

    QVector<qint64> ids;
    for (qsizetype i = 0; i < items.size();) {
        const int next = positionOf(items.at(i));
        const bool atEnd = next == static_cast<int>(rows_.size());
        const DateGroup firstGroup = groupOf(items.at(i));
        const bool joinsNext = !atEnd && keyAt(next) == firstGroup.key;
        // The row above `next` is its heading whenever the groups differ.
        const int at = joinsNext || atEnd ? next : next - 1;

        std::optional<qint64> key = joinsNext ? firstGroup.key : keyAt(at - 1);
        std::vector<ListRow> added;
        // Everything that lands in the same gap goes in with one signal.
        for (; i < items.size(); ++i) {
            const DateGroup group = groupOf(items.at(i));
            if (!added.empty()) {
                if (positionOf(items.at(i)) != next) break;
                if ((!atEnd && keyAt(next) == group.key) != joinsNext) break;
            }
            if (key != group.key) {
                added.emplace_back(DateHeaderRow{group});
                key = group.key;
            }
            added.emplace_back(ArticleRow{items.at(i), {}, false, false});
            ids.append(items.at(i).id);
        }
        beginInsertRows({}, at, at + static_cast<int>(added.size()) - 1);
        rows_.insert(rows_.begin() + at, std::make_move_iterator(added.begin()),
                     std::make_move_iterator(added.end()));
        rebuildIndex(at);
        endInsertRows();
    }
    requestImages(ids);
}

void ArticleListModel::moveItem(const ArticleListItem& item) {
    int from = rowOf(item.id);
    if (from < 0) return;
    // An article that now belongs below the last page read is left for that page.
    if (hasMore_ && cursor_) {
        ArticleListItem last;
        last.id = cursor_->id;
        last.publishedAt = cursor_->publishedAt;
        last.searchRank = cursor_->rank;
        if (!sortsBefore(item, last)) {
            removeModelRows({from});
            return;
        }
    }
    int count = 1;  // The copies listed under an article move with it.
    while (articleAt(from + count) && articleAt(from + count)->isDuplicate) ++count;
    std::get<ArticleRow>(rows_[static_cast<std::size_t>(from)]).item = item;

    const int size = static_cast<int>(rows_.size());
    int next = 0;  // The first other article that now comes after this one.
    for (; next < size; ++next) {
        const ArticleRow* other = articleAt(next);
        if (next != from && other && !other->isDuplicate && sortsBefore(item, other->item)) break;
    }
    const auto keyAt = [this](int index) {
        return std::get<DateHeaderRow>(row(headerRowFor(index))).group.key;
    };
    const DateGroup group = groupOf(item);
    const bool joinsNext = next < size && keyAt(next) == group.key;
    int to = next;
    if (!joinsNext && next < size && !articleAt(next - 1)) to = next - 1;  // Above its heading.
    if (!joinsNext && (to == 0 || keyAt(to - 1) != group.key)) {
        beginInsertRows({}, to, to);
        rows_.insert(rows_.begin() + to, DateHeaderRow{group});
        rebuildIndex(0);
        endInsertRows();
        if (to <= from) ++from;
        ++to;
    }
    if (to < from || to > from + count) {
        beginMoveRows({}, from, from + count - 1, {}, to);
        const auto begin = rows_.begin();
        if (to < from) {
            std::rotate(begin + to, begin + from, begin + from + count);
        } else {
            std::rotate(begin + from, begin + from + count, begin + to);
        }
        rebuildIndex(0);
        endMoveRows();
    }
    removeEmptyHeaders();
    const int now = rowOf(item.id);
    emit dataChanged(index(now), index(now));
}

void ArticleListModel::removeEmptyHeaders() {
    for (int i = static_cast<int>(rows_.size()) - 1; i >= 0; --i) {
        if (articleAt(i) || (i + 1 < static_cast<int>(rows_.size()) && articleAt(i + 1))) continue;
        beginRemoveRows({}, i, i);
        rows_.erase(rows_.begin() + i);
        rebuildIndex(0);
        endRemoveRows();
    }
}

void ArticleListModel::removeModelRows(const QVector<int>& rows) {
    std::vector<bool> drop(rows_.size(), false);
    for (const int index : rows) {
        drop[static_cast<std::size_t>(index)] = true;
        if (articleAt(index)->isDuplicate) continue;
        // The copies listed under an article go with it.
        for (int copy = index + 1; articleAt(copy) && articleAt(copy)->isDuplicate; ++copy) {
            drop[static_cast<std::size_t>(copy)] = true;
        }
    }
    // A heading stays while anything under it stays.
    bool keeps = false;
    for (std::size_t i = rows_.size(); i-- > 0;) {
        if (std::holds_alternative<DateHeaderRow>(rows_[i])) {
            drop[i] = !keeps;
            keeps = false;
        } else if (!drop[i]) {
            keeps = true;
        }
    }
    for (int last = static_cast<int>(rows_.size()) - 1; last >= 0; --last) {
        if (!drop[static_cast<std::size_t>(last)]) continue;
        int first = last;
        while (first > 0 && drop[static_cast<std::size_t>(first - 1)]) --first;
        beginRemoveRows({}, first, last);
        rows_.erase(rows_.begin() + first, rows_.begin() + last + 1);
        rebuildIndex(0);
        endRemoveRows();
        last = first;
    }
}

void ArticleListModel::refresh(const QVector<qint64>& loadedIds) {
    const quint64 generation = *generation_;
    engine_
        .submit(StoragePriority::Interactive,
                [loadedIds](StorageContext& context) {
                    ItemsResult result;
                    // Without the view's filter: articles that left the view stay in the list.
                    if (auto failure =
                            itemsById(context.db, Scope::all(), {}, loadedIds, &result.items)) {
                        result.error = failure->message;
                    }
                    return result;
                })
        .then(this, [this, generation, loadedIds](QFuture<ItemsResult> future) {
            if (generation != *generation_) return;
            const auto result = resultOf(future);
            if (result && result->error.isEmpty()) applyRefresh(loadedIds, result->items);
        });
}

void ArticleListModel::applyRefresh(const QVector<qint64>& asked,
                                    const QVector<ArticleListItem>& items) {
    QMap<int, QVector<int>> changed;  // Row -> roles.
    QVector<ArticleListItem> moved;
    QSet<qint64> found;
    QStringList orphans;
    for (const ArticleListItem& item : items) {
        found.insert(item.id);
        const int index = rowOf(item.id);
        if (index < 0) continue;
        auto& article = std::get<ArticleRow>(rows_[static_cast<std::size_t>(index)]);
        ArticleListItem& old = article.item;
        QVector<int> roles;
        if (old.isRead != item.isRead) roles << IsReadRole;
        if (old.isStarred != item.isStarred) roles << IsStarredRole;
        if (old.hasNote != item.hasNote) roles << HasNoteRole;
        if (old.hasTags != item.hasTags) roles << HasTagsRole;
        if (old.title != item.title || old.excerpt != item.excerpt || old.author != item.author
            || old.feedTitle != item.feedTitle) {
            roles << Qt::DisplayRole;
        }
        const bool dateChanged = old.publishedAt != item.publishedAt;
        ArticleListItem merged = item;
        merged.duplicateCount = old.duplicateCount;
        // These come only from a search query.
        merged.searchRank = old.searchRank;
        merged.searchSnippet = old.searchSnippet;
        if (dateChanged && isDated() && !article.isDuplicate) {
            moved.append(merged);
            continue;
        }
        if (dateChanged) roles << PublishedAtRole;
        old = merged;
        if (!roles.isEmpty()) changed.insert(index, roles);
    }

    // One signal per run of rows that changed the same way.
    for (auto it = changed.cbegin(); it != changed.cend();) {
        const QVector<int> roles = it.value();
        QVector<int> rows;
        for (; it != changed.cend() && it.value() == roles; ++it) rows.append(it.key());
        emitChanged(rows, roles);
    }

    QVector<int> gone;
    for (const qint64 id : asked) {
        const int index = rowOf(id);
        if (index < 0 || found.contains(id)) continue;
        gone.append(index);
        if (articleAt(index)->item.duplicateCount > 0) {
            orphans.append(articleAt(index)->item.hash);
        }
    }
    if (gone.isEmpty() && moved.isEmpty()) return;
    emit aboutToPatch();
    if (!gone.isEmpty()) removeModelRows(gone);
    for (const ArticleListItem& item : std::as_const(moved)) moveItem(item);
    emit patched();
    if (!orphans.isEmpty()) findMatches({}, orphans);
}

void ArticleListModel::emitChanged(const QVector<int>& rows, const QVector<int>& roles) {
    QVector<int> sorted = rows;
    std::sort(sorted.begin(), sorted.end());
    for (qsizetype i = 0; i < sorted.size();) {
        const int first = sorted.at(i);
        int last = first;
        // A heading between two changed articles does not split the run.
        while (++i < sorted.size()
               && (sorted.at(i) == last + 1
                   || (sorted.at(i) == last + 2 && !articleAt(last + 1)))) {
            last = sorted.at(i);
        }
        emit dataChanged(index(first), index(last), roles);
    }
}

void ArticleListModel::requestImages(const QVector<qint64>& ids) {
    if (ids.isEmpty()) return;
    const quint64 generation = *generation_;
    // Separate from the page: finding images reads whole article bodies.
    engine_
        .submit(StoragePriority::Interactive,
                [ids](StorageContext& context) {
                    ImagesResult result;
                    if (auto failure = storage::ArticleListRepository(context.db)
                                           .previewImages(ids, &result.urls)) {
                        result.error = failure->message;
                    }
                    return result;
                })
        .then(this, [this, generation](QFuture<ImagesResult> future) {
            if (generation != *generation_) return;
            const auto result = resultOf(future);
            if (!result) return;
            QVector<int> rows;
            for (auto it = result->urls.cbegin(); it != result->urls.cend(); ++it) {
                const int index = rowOf(it.key());
                if (index < 0) continue;
                std::get<ArticleRow>(rows_[static_cast<std::size_t>(index)]).imageUrl = it.value();
                rows.append(index);
            }
            emitChanged(rows, {ImageUrlRole});
        });
}

void ArticleListModel::toggleDuplicates(qint64 articleId) {
    const int index = rowOf(articleId);
    const ArticleRow* article = articleAt(index);
    if (!article || article->isDuplicate) return;
    if (article->isExpanded) {
        QVector<int> copies;
        for (int copy = index + 1; articleAt(copy) && articleAt(copy)->isDuplicate; ++copy) {
            copies.append(copy);
        }
        std::get<ArticleRow>(rows_[static_cast<std::size_t>(index)]).isExpanded = false;
        if (!copies.isEmpty()) removeModelRows(copies);
        emitChanged({index}, {DuplicateCountRole});
        return;
    }
    if (article->item.duplicateCount == 0) return;

    const ListQuery query = effectiveQuery();
    const quint64 generation = *generation_;
    engine_
        .submit(StoragePriority::Interactive,
                [query, hash = article->item.hash](StorageContext& context) {
                    ItemsResult result;
                    if (auto failure =
                            storage::ArticleListRepository(context.db)
                                .sameHash(query.scope, query.filter, {hash}, &result.items)) {
                        result.error = failure->message;
                    }
                    return result;
                })
        .then(this, [this, generation, articleId, query](QFuture<ItemsResult> future) {
            if (generation != *generation_) return;
            const auto result = resultOf(future);
            const int row = rowOf(articleId);
            const ArticleRow* target = articleAt(row);
            if (!result || !target || target->isExpanded) return;
            const storage::DuplicateGroups groups = storage::groupDuplicates(
                duplicateKeys(result->items), qint64{query.duplicateWindowHours} * 3600);
            // An article read in the Unread tab is still shown but no longer in the query, so its
            // group cannot be found through its own id.
            const auto known = groups.primaryOf.constFind(articleId);
            std::vector<ListRow> copies;
            for (const ArticleListItem& item : result->items) {
                if (item.id == articleId || rowById_.contains(item.id)) continue;
                if (known != groups.primaryOf.constEnd()
                    && groups.primaryOf.value(item.id) != *known) {
                    continue;
                }
                copies.emplace_back(ArticleRow{item, {}, true, false});
            }
            auto& article = std::get<ArticleRow>(rows_[static_cast<std::size_t>(row)]);
            article.item.duplicateCount = static_cast<int>(copies.size());
            article.isExpanded = !copies.empty();
            if (!copies.empty()) {
                beginInsertRows({}, row + 1, row + static_cast<int>(copies.size()));
                rows_.insert(rows_.begin() + row + 1, std::make_move_iterator(copies.begin()),
                             std::make_move_iterator(copies.end()));
                rebuildIndex(row);
                endInsertRows();
            }
            emitChanged({row}, {DuplicateCountRole});
        });
}

qint64 ArticleListModel::todayStart() const { return startOfDay(now_(), zone_); }

void ArticleListModel::regroup() {
    const qint64 previous = std::exchange(today_, startOfDay(now_(), zone_));
    const bool turned = today_ != previous;
    // Posts that were today's are not any more.
    const bool todayOnly = query_.scope.kind == Scope::Kind::Today
                           || (query_.filter.within
                               && query_.filter.within->kind == Scope::Kind::Today);
    if (turned && todayOnly) {
        QVector<int> old;
        for (int row = 0; row < rowCount(); ++row) {
            const ArticleRow* article = articleAt(row);
            if (article && article->item.publishedAt < today_) old.append(row);
        }
        if (!old.isEmpty()) {
            emit aboutToPatch();
            removeModelRows(old);
            emit patched();
        }
    }
    if (turned) emit dayChanged();
    if (rows_.empty()) return;
    emit aboutToPatch();
    emit layoutAboutToBeChanged();
    const QModelIndexList before = persistentIndexList();
    QVector<qint64> ids;
    ids.reserve(before.size());
    for (const QModelIndex& index : before) {
        const ArticleRow* article = articleAt(index.row());
        ids.append(article ? article->item.id : 0);
    }

    std::vector<ListRow> grouped;
    grouped.reserve(rows_.size());
    std::optional<qint64> key;
    for (ListRow& old : rows_) {
        auto* article = std::get_if<ArticleRow>(&old);
        if (!article) continue;
        if (!article->isDuplicate) {
            const DateGroup group = groupOf(article->item);
            if (key != group.key) grouped.emplace_back(DateHeaderRow{group});
            key = group.key;
        }
        grouped.emplace_back(std::move(*article));
    }
    rows_ = std::move(grouped);
    rebuildIndex();

    QModelIndexList after;
    after.reserve(ids.size());
    for (const qint64 id : std::as_const(ids)) {
        after.append(id == 0 ? QModelIndex() : index(rowOf(id)));
    }
    changePersistentIndexList(before, after);
    emit layoutChanged();
    emit patched();
}

// ---- QAbstractListModel ----

int ArticleListModel::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : static_cast<int>(rows_.size());
}

QVariant ArticleListModel::data(const QModelIndex& index, int role) const {
    if (!checkIndex(index, CheckIndexOption::IndexIsValid)) return {};
    if (const auto* header = std::get_if<DateHeaderRow>(&row(index.row()))) {
        switch (role) {
        case Qt::DisplayRole:
        case Qt::AccessibleTextRole:
            return header->group.label;
        case ArticleIdRole:
            return qint64{0};
        case IsHeaderRole:
            return true;
        default:
            return {};
        }
    }
    const ArticleRow& article = std::get<ArticleRow>(row(index.row()));
    const ArticleListItem& item = article.item;
    switch (role) {
    case Qt::DisplayRole:
        return item.title.isEmpty() ? tr("Untitled") : item.title;
    case Qt::AccessibleTextRole: {
        QStringList parts{item.isRead ? tr("Read") : tr("Unread")};
        if (item.isStarred) parts << tr("starred");
        parts << (item.title.isEmpty() ? tr("Untitled") : item.title) << item.feedTitle
              << QLocale().toString(QDateTime::fromSecsSinceEpoch(item.publishedAt, zone_),
                                    QLocale::ShortFormat);
        if (item.duplicateCount > 0) {
            parts << tr("%n duplicate(s)", nullptr, item.duplicateCount);
        }
        return parts.join(QStringLiteral(", "));
    }
    case ArticleIdRole:
        return item.id;
    case IsHeaderRole:
        return false;
    case IsReadRole:
        return item.isRead;
    case IsStarredRole:
        return item.isStarred;
    case HasNoteRole:
        return item.hasNote;
    case HasTagsRole:
        return item.hasTags;
    case DuplicateCountRole:
        return item.duplicateCount;
    case PublishedAtRole:
        return item.publishedAt;
    case ImageUrlRole:
        return article.imageUrl;
    default:
        return {};
    }
}

Qt::ItemFlags ArticleListModel::flags(const QModelIndex& index) const {
    if (!index.isValid()) return Qt::NoItemFlags;
    if (!articleAt(index.row())) return Qt::ItemNeverHasChildren;
    return Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDragEnabled
         | Qt::ItemNeverHasChildren;
}

bool ArticleListModel::canFetchMore(const QModelIndex& parent) const {
    return !parent.isValid() && state_ == State::Ready && hasMore_ && !loadingMore_;
}

void ArticleListModel::fetchMore(const QModelIndex& parent) {
    if (!canFetchMore(parent)) return;
    loadingMore_ = true;
    load(false);
}

QStringList ArticleListModel::mimeTypes() const { return {mimeType()}; }

QMimeData* ArticleListModel::mimeData(const QModelIndexList& indexes) const {
    QByteArrayList ids;
    QStringList titles;
    for (const QModelIndex& index : indexes) {
        const ArticleRow* article = articleAt(index.row());
        if (!article) continue;
        ids << QByteArray::number(article->item.id);
        titles << article->item.title;
    }
    auto* data = new QMimeData;
    data->setData(mimeType(), ids.join(','));
    data->setText(titles.join(QLatin1Char('\n')));
    return data;
}

}  // namespace tide::ui
