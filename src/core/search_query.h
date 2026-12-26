// Turns what a user types into the search field into a safe FTS5 expression plus typed filters.
#pragma once

#include <QHashFunctions>
#include <QString>
#include <QStringList>
#include <QTimeZone>
#include <QVector>

#include <optional>

namespace tide::core {

// Looks up the names used in feed:, folder: and tag: filters. Matching rules (case, partial names)
// are the implementation's choice.
class ISearchNameResolver {
public:
    virtual ~ISearchNameResolver() = default;

    // Every row the name could mean: empty when unknown, several when ambiguous.
    virtual QVector<qint64> feedIds(const QString& name) const = 0;
    virtual QVector<qint64> folderIds(const QString& name) const = 0;
    virtual QVector<qint64> tagIds(const QString& name) const = 0;
};

enum class SearchNameKind { Feed, Folder, Tag };

// Qt 6.4 lacks automatic qHash support for enum classes inside QHash<std::pair<...>>.
#if QT_VERSION < QT_VERSION_CHECK(6, 5, 0)
inline size_t qHash(SearchNameKind kind, size_t seed = 0) noexcept {
    return ::qHash(static_cast<int>(kind), seed);
}
#endif

// A name filter that did not resolve to exactly one row.
struct SearchNameIssue {
    SearchNameKind kind = SearchNameKind::Feed;
    QString name;
    QVector<qint64> candidates;  // Empty when nothing matched.
};

// Each filter is independent and all of them apply together. Repeating one keeps the last value.
struct SearchFilters {
    // The name as typed, and its row id once resolved. A name without an id is listed in
    // SearchQuery::unresolved or ::ambiguous and must not be treated as "no filter".
    QString feedName;
    std::optional<qint64> feedId;
    QString folderName;
    std::optional<qint64> folderId;
    QString tagName;
    std::optional<qint64> tagId;

    std::optional<bool> isUnread;   // is:unread gives true, is:read gives false.
    std::optional<bool> isStarred;  // is:starred.
    std::optional<bool> hasNote;    // has:note.

    // Bounds on published_at in epoch seconds: after <= published_at < before.
    std::optional<qint64> after;
    std::optional<qint64> before;

    bool isEmpty() const;
};

struct SearchQuery {
    // Bind to `article_fts MATCH ?`. Empty when there is no term to search for; FTS5 rejects an
    // empty expression, so leave the clause out then.
    QString matchExpression;

    // Set only when every term is negated, which FTS5 cannot express. Bind excludedMatch() to
    // `a.id NOT IN (SELECT rowid FROM article_fts WHERE article_fts MATCH ?)`.
    QStringList excludedTerms;
    QString excludedMatch() const;

    // Words with "+" or "#" in them. The index drops those characters, so "C++" also matches a
    // lone "C": a result must hold each of these as written as well.
    QStringList literalTerms;

    SearchFilters filters;
    QVector<SearchNameIssue> ambiguous;
    QVector<SearchNameIssue> unresolved;

    // Relevance needs a match to rank, so a filter-only search is ordered by date.
    bool sortRelevance = false;

    // Nothing to search for: no terms and no filters.
    bool isEmpty() const;
};

// Everything the parser may not look up itself, so a given input always parses the same way.
struct SearchParseContext {
    qint64 now = 0;                                // Epoch seconds; the reference for 7d and today.
    QTimeZone zone = QTimeZone::systemTimeZone();  // Whose midnight today and dates mean.
    const ISearchNameResolver* resolver = nullptr;  // Null leaves every name unresolved.
};

// Never fails: whatever is not a valid filter is searched for as literal text. The resulting
// expressions are valid FTS5 for any input.
SearchQuery parseSearchQuery(const QString& input, const SearchParseContext& context);

// One FTS5 string token, so nothing in `term` can act as query syntax.
QString quoteFtsTerm(const QString& term);

// `"a" "b" NOT ("c" OR "d")`. Empty when `terms` is empty, because FTS5 has no unary NOT.
QString toFtsMatch(const QStringList& terms, const QStringList& excluded);

}  // namespace tide::core
