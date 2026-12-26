// The articles of one view, loaded page by page and patched in place as the database changes.
//
// An article that stops matching the view, such as one read in the Unread tab, stays until the
// view is loaded again, so nothing disappears from under the cursor.
#pragma once

#include <QAbstractListModel>
#include <QHash>
#include <QMimeData>
#include <QTimeZone>
#include <QTimer>
#include <QVector>

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "core/types.h"
#include "storage/repositories/query_builder.h"
#include "ui/list/article_row.h"

namespace tide::storage {
class StorageEngine;
}  // namespace tide::storage


namespace tide::ui {

// Everything that decides which articles the list shows, and in which order.
struct ListQuery {
    Scope scope;
    storage::PageFilter filter;  // `todayStart` is filled in by the model.
    SortOrder sort = SortOrder::PublishedDesc;
    // Ignored when sorting by relevance.
    bool collapseDuplicates = false;
    int duplicateWindowHours = 72;
};

class ArticleListModel : public QAbstractListModel {
    Q_OBJECT

public:
    enum Role {
        ArticleIdRole = Qt::UserRole + 1,  // qint64; 0 for a heading.
        IsHeaderRole,
        IsReadRole,
        IsStarredRole,
        HasNoteRole,
        HasTagsRole,
        DuplicateCountRole,
        PublishedAtRole,
        ImageUrlRole,
    };
    enum class State { Idle, Loading, Ready, Failed };

    static constexpr int kPageSize = 200;
    // The format of a dragged article: its ids in decimal, separated by commas.
    static QString mimeType() { return QStringLiteral("application/x-tide-article-ids"); }

    explicit ArticleListModel(storage::StorageEngine& engine, QObject* parent = nullptr);
    ~ArticleListModel() override;

    void setQuery(const ListQuery& query);
    const ListQuery& query() const { return query_; }
    void reload();

    State state() const { return state_; }
    QString error() const { return error_; }
    bool isEmpty() const { return rows_.empty(); }
    bool isLoadingMore() const { return loadingMore_; }

    const ListRow& row(int index) const { return rows_[static_cast<std::size_t>(index)]; }
    // Null for a heading or an index out of range.
    const ArticleRow* articleAt(int index) const;
    // -1 when the article is not loaded.
    int rowOf(qint64 articleId) const { return rowById_.value(articleId, -1); }
    // The heading above `index`, or its own when it is one.
    int headerRowFor(int index) const;
    // The next article row in the direction of `step` (1 or -1), or -1.
    int nextArticle(int from, int step) const;

    // Shows or hides the copies of a collapsed article under it.
    void toggleDuplicates(qint64 articleId);

    // The clock and the time zone of the headings, for tests.
    void setClock(std::function<qint64()> now, const QTimeZone& zone);
    qint64 now() const { return now_(); }
    const QTimeZone& zone() const { return zone_; }
    // Puts every article under the right heading again. Runs by itself when the day changes.
    void regroup();
    // Where "today" starts for this list; a Today query made elsewhere must use the same.
    qint64 todayStart() const;

    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    Qt::ItemFlags flags(const QModelIndex& index) const override;
    bool canFetchMore(const QModelIndex& parent) const override;
    void fetchMore(const QModelIndex& parent) override;
    QStringList mimeTypes() const override;
    QMimeData* mimeData(const QModelIndexList& indexes) const override;

signals:
    void stateChanged();
    // A page has arrived, the first or a later one.
    void pageLoaded();
    // The calendar day turned, so what "today" holds changed with it.
    void dayChanged();
    // Around a change of rows caused by the database, so a view can keep its place.
    void aboutToPatch();
    void patched();

private:
    struct PageResult;
    struct MatchResult;

    void load(bool firstPage);
    void onPage(const PageResult& page, bool firstPage);
    void onInserted(const QVector<qint64>& ids);
    void onChanged(const QVector<qint64>& ids);
    void onRemoved(const QVector<qint64>& ids);
    // Looks for new members of the view among `ids` and the articles sharing `hashes`.
    void findMatches(const QVector<qint64>& ids, const QStringList& hashes);
    void applyMatches(const MatchResult& matches);
    void refresh(const QVector<qint64>& loadedIds);
    void applyRefresh(const QVector<qint64>& asked, const QVector<ArticleListItem>& items);
    void insertItems(QVector<ArticleListItem> items);
    // Moves a row whose date changed to where it now belongs, so that it stays selected.
    void moveItem(const ArticleListItem& item);
    void removeEmptyHeaders();
    void removeModelRows(const QVector<int>& rows);
    void requestImages(const QVector<qint64>& ids);
    void emitChanged(const QVector<int>& rows, const QVector<int>& roles);

    bool isDated() const { return query_.sort != SortOrder::RelevanceAsc; }
    bool collapses() const;
    // True when `a` belongs above `b`.
    bool sortsBefore(const ArticleListItem& a, const ArticleListItem& b) const;
    DateGroup groupOf(const ArticleListItem& item) const;
    void rebuildIndex(int from = 0);
    void setState(State state, const QString& error = {});
    ListQuery effectiveQuery() const;

    storage::StorageEngine& engine_;
    ListQuery query_;
    std::vector<ListRow> rows_;
    QHash<qint64, int> rowById_;
    State state_ = State::Idle;
    QString error_;

    std::optional<KeysetCursor> cursor_;  // The last row read, whether shown or collapsed.
    bool hasMore_ = false;
    bool loadingMore_ = false;
    // Raised by every new query; results and queued commands of older ones are dropped.
    std::shared_ptr<std::atomic<quint64>> generation_;

    std::function<qint64()> now_;
    QTimeZone zone_;
    bool fixedZone_ = false;
    qint64 today_ = 0;
    QTimer dayTimer_;
};

}  // namespace tide::ui
