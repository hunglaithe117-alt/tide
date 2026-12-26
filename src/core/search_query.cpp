#include "core/search_query.h"

#include <QChar>
#include <QDate>
#include <QDateTime>

namespace tide::core {
namespace {

// Far beyond anything typed by hand; keeps a pasted document from becoming a query.
constexpr qsizetype kMaxInputLength = 4096;
constexpr qsizetype kMaxTerms = 64;
constexpr int kMaxDays = 36500;
constexpr qint64 kSecondsPerDay = 86400;

// Whether the index's unicode61 tokenizer finds at least one token in `text`. A term without any
// matches nothing, so "C++ ***" would return no results if the second term were kept.
bool hasIndexableText(const QString& text) {
    for (qsizetype i = 0; i < text.size(); ++i) {
        char32_t codePoint = text.at(i).unicode();
        if (text.at(i).isHighSurrogate() && i + 1 < text.size() &&
            text.at(i + 1).isLowSurrogate()) {
            codePoint = QChar::surrogateToUcs4(text.at(i), text.at(i + 1));
            ++i;
        }
        if (QChar::isLetterOrNumber(codePoint) ||
            QChar::category(codePoint) == QChar::Other_PrivateUse) {
            return true;
        }
    }
    return false;
}

// Control characters separate words. A NUL in particular would end the expression early inside
// SQLite and leave its quote unbalanced.
QString normalized(const QString& input) {
    QString text = input.left(kMaxInputLength);
    for (QChar& c : text) {
        if (c.category() == QChar::Other_Control) {
            c = u' ';
        }
    }
    return text;
}

struct Token {
    QString text;   // Without quotes and without the leading '-'.
    QString key;    // Lowercase filter key, or empty for plain text.
    QString value;  // Filter value, without quotes.
    bool negated = false;
};

bool isFilterKey(const QString& key) {
    return key == QLatin1String("feed") || key == QLatin1String("folder") ||
           key == QLatin1String("tag") || key == QLatin1String("is") ||
           key == QLatin1String("has") || key == QLatin1String("after") ||
           key == QLatin1String("before");
}

// Grammar:
//   query  := token*                       separated by whitespace
//   token  := '-' text | text | filter
//   text   := '"' anything '"' | word      a missing closing quote runs to the end
//   filter := key ':' ( '"' anything '"' | word )
//   key    := feed | folder | tag | is | has | after | before
class Lexer {
public:
    explicit Lexer(QString text) : text_(std::move(text)) {}

    bool next(Token* token) {
        while (pos_ < text_.size() && text_.at(pos_).isSpace()) {
            ++pos_;
        }
        if (pos_ >= text_.size()) {
            return false;
        }
        *token = Token{};
        if (text_.at(pos_) == u'-' && pos_ + 1 < text_.size() && !text_.at(pos_ + 1).isSpace()) {
            token->negated = true;
            ++pos_;
        }
        if (text_.at(pos_) == u'"') {
            token->text = quoted();
            return true;
        }

        const qsizetype start = pos_;
        const qsizetype end = wordEnd();
        const qsizetype colon = text_.indexOf(u':', start);
        if (!token->negated && colon >= 0 && colon < end) {
            const QString key = text_.mid(start, colon - start).toLower();
            if (isFilterKey(key)) {
                token->key = key;
                pos_ = colon + 1;
                token->value = pos_ < text_.size() && text_.at(pos_) == u'"' ? quoted() : word();
                token->text = text_.mid(start, colon + 1 - start) + token->value;
                return true;
            }
        }
        token->text = word();
        return true;
    }

private:
    qsizetype wordEnd() const {
        qsizetype end = pos_;
        while (end < text_.size() && !text_.at(end).isSpace()) {
            ++end;
        }
        return end;
    }

    QString word() {
        const qsizetype start = pos_;
        pos_ = wordEnd();
        return text_.mid(start, pos_ - start);
    }

    QString quoted() {
        const qsizetype start = pos_ + 1;
        const qsizetype close = text_.indexOf(u'"', start);
        const qsizetype end = close < 0 ? text_.size() : close;
        pos_ = close < 0 ? end : end + 1;
        return text_.mid(start, end - start);
    }

    QString text_;
    qsizetype pos_ = 0;
};

std::optional<qint64> localMidnight(const QDate& date, const QTimeZone& zone) {
    const QDateTime start = date.startOfDay(zone);
    return start.isValid() ? std::optional<qint64>(start.toSecsSinceEpoch()) : std::nullopt;
}

// `YYYY-MM-DD`, `<n>d` or `today`.
std::optional<qint64> parseDate(const QString& raw, const SearchParseContext& context) {
    const QString value = raw.trimmed().toLower();
    if (value == QLatin1String("today")) {
        return localMidnight(QDateTime::fromSecsSinceEpoch(context.now, context.zone).date(),
                             context.zone);
    }
    if (value.endsWith(u'd')) {
        for (const QChar c : value.chopped(1)) {
            if (c < u'0' || c > u'9') {
                return std::nullopt;
            }
        }
        bool ok = false;
        const int days = value.chopped(1).toInt(&ok);
        return ok && days <= kMaxDays ? std::optional<qint64>(context.now - days * kSecondsPerDay)
                                      : std::nullopt;
    }
    const QDate date = QDate::fromString(value, QStringLiteral("yyyy-MM-dd"));
    return date.isValid() ? localMidnight(date, context.zone) : std::nullopt;
}

class Parser {
public:
    explicit Parser(const SearchParseContext& context) : context_(context) {}

    SearchQuery parse(const QString& input) {
        Lexer lexer(normalized(input));
        Token token;
        while (lexer.next(&token)) {
            if (!token.key.isEmpty() && applyFilter(token.key, token.value)) {
                continue;
            }
            QStringList& target = token.negated ? excluded_ : terms_;
            const QString term = token.text.simplified();
            if (terms_.size() + excluded_.size() < kMaxTerms && hasIndexableText(term) &&
                !target.contains(term)) {
                target.append(term);
            }
        }

        resolveNames();
        query_.matchExpression = toFtsMatch(terms_, excluded_);
        for (const QString& term : std::as_const(terms_)) {
            if (term.contains(u'+') || term.contains(u'#')) query_.literalTerms.append(term);
        }
        if (terms_.isEmpty()) {
            query_.excludedTerms = excluded_;
        }
        query_.sortRelevance = !query_.matchExpression.isEmpty();
        return std::move(query_);
    }

private:
    // False means "not a valid filter": the caller then searches for the text itself.
    bool applyFilter(const QString& key, const QString& rawValue) {
        const QString value = rawValue.simplified();
        if (value.isEmpty()) {
            return false;
        }
        if (key == QLatin1String("feed")) {
            query_.filters.feedName = value;
            return true;
        }
        if (key == QLatin1String("folder")) {
            query_.filters.folderName = value;
            return true;
        }
        if (key == QLatin1String("tag")) {
            query_.filters.tagName = value;
            return true;
        }
        if (key == QLatin1String("is")) {
            return applyState(value.toLower());
        }
        if (key == QLatin1String("has")) {
            if (value.compare(QLatin1String("note"), Qt::CaseInsensitive) != 0) {
                return false;
            }
            query_.filters.hasNote = true;
            return true;
        }
        const std::optional<qint64> bound = parseDate(value, context_);
        if (!bound.has_value()) {
            return false;
        }
        (key == QLatin1String("after") ? query_.filters.after : query_.filters.before) = bound;
        return true;
    }

    bool applyState(const QString& state) {
        if (state == QLatin1String("unread") || state == QLatin1String("read")) {
            query_.filters.isUnread = state == QLatin1String("unread");
            return true;
        }
        if (state == QLatin1String("starred")) {
            query_.filters.isStarred = true;
            return true;
        }
        return false;
    }

    void resolveNames() {
        SearchFilters& filters = query_.filters;
        const ISearchNameResolver* resolver = context_.resolver;
        if (!filters.feedName.isEmpty()) {
            QVector<qint64> ids;
            if (resolver != nullptr) {
                ids = resolver->feedIds(filters.feedName);
            }
            // A feed may also be given by row id; a feed actually named "42" wins.
            bool isNumber = false;
            const qint64 id = filters.feedName.toLongLong(&isNumber);
            if (ids.isEmpty() && isNumber && id > 0) {
                ids.append(id);
            }
            settle(SearchNameKind::Feed, filters.feedName, ids, &filters.feedId);
        }
        if (!filters.folderName.isEmpty()) {
            settle(
                SearchNameKind::Folder, filters.folderName,
                resolver == nullptr ? QVector<qint64>{} : resolver->folderIds(filters.folderName),
                &filters.folderId);
        }
        if (!filters.tagName.isEmpty()) {
            settle(SearchNameKind::Tag, filters.tagName,
                   resolver == nullptr ? QVector<qint64>{} : resolver->tagIds(filters.tagName),
                   &filters.tagId);
        }
    }

    void settle(SearchNameKind kind, const QString& name, const QVector<qint64>& ids,
                std::optional<qint64>* id) {
        if (ids.size() == 1) {
            *id = ids.constFirst();
        } else {
            (ids.isEmpty() ? query_.unresolved : query_.ambiguous)
                .append(SearchNameIssue{kind, name, ids});
        }
    }

    const SearchParseContext& context_;
    SearchQuery query_;
    QStringList terms_;
    QStringList excluded_;
};

QString joinQuoted(const QStringList& terms, const QString& separator) {
    QStringList quoted;
    quoted.reserve(terms.size());
    for (const QString& term : terms) {
        quoted.append(quoteFtsTerm(term));
    }
    return quoted.join(separator);
}

}  // namespace

bool SearchFilters::isEmpty() const {
    return feedName.isEmpty() && !feedId && folderName.isEmpty() && !folderId &&
           tagName.isEmpty() && !tagId && !isUnread && !isStarred && !hasNote && !after && !before;
}

QString SearchQuery::excludedMatch() const {
    return joinQuoted(excludedTerms, QStringLiteral(" OR "));
}

bool SearchQuery::isEmpty() const {
    return matchExpression.isEmpty() && excludedTerms.isEmpty() && filters.isEmpty();
}

QString quoteFtsTerm(const QString& term) {
    QString escaped = term;
    escaped.remove(QChar(u'\0'));
    escaped.replace(u'"', QStringLiteral("\"\""));
    return u'"' + escaped + u'"';
}

QString toFtsMatch(const QStringList& terms, const QStringList& excluded) {
    if (terms.isEmpty()) {
        return {};
    }
    // Adjacent strings are an implicit AND, which binds tighter than NOT.
    const QString match = joinQuoted(terms, QStringLiteral(" "));
    if (excluded.isEmpty()) {
        return match;
    }
    // One OR group instead of chained NOTs: FTS5 limits how deep an expression may nest.
    const QString group = joinQuoted(excluded, QStringLiteral(" OR "));
    return match + QStringLiteral(" NOT ") + (excluded.size() == 1 ? group : u'(' + group + u')');
}

SearchQuery parseSearchQuery(const QString& input, const SearchParseContext& context) {
    return Parser(context).parse(input);
}

}  // namespace tide::core
