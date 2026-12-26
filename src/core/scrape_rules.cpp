#include "core/scrape_rules.h"

#include <QDateTime>
#include <QLocale>
#include <QRegularExpression>
#include <QSet>
#include <QTimeZone>

#include "core/date_parser.h"
#include "core/feed_items.h"
#include "core/feed_parser.h"
#include "core/guid.h"
#include "core/scrape_dom.h"
#include "core/scrape_text.h"

namespace tide::core {
namespace {

constexpr int kMaxDateText = 300;

std::optional<qint64> epochOf(QDate date) {
    if (!date.isValid() || date.year() < 1990) return std::nullopt;
    return QDateTime(date, QTime(0, 0), QTimeZone::utc()).toSecsSinceEpoch();
}

int monthFromName(const QString& name) {
    static const QString names = QStringLiteral("janfebmaraprmayjunjulaugsepoctnovdec");
    const qsizetype at = names.indexOf(name.left(3).toLower());
    return at >= 0 && at % 3 == 0 ? static_cast<int>(at / 3) + 1 : 0;
}

const QString kMonth = QStringLiteral(
    "(jan(?:uary)?|feb(?:ruary)?|mar(?:ch)?|apr(?:il)?|may|june?|july?|aug(?:ust)?|"
    "sept?(?:ember)?|oct(?:ober)?|nov(?:ember)?|dec(?:ember)?)\\.?");

std::optional<qint64> dateOf(const ScrapeDocument& page, const ScrapeNode& item,
                             const ScrapeRules& rules) {
    ScrapeNode node = page.first(rules.date.isEmpty() ? QStringLiteral("time") : rules.date, item);
    if (node.isNull()) return std::nullopt;
    if (node.attribute("datetime").isEmpty()) {
        const ScrapeNode inner = page.first(QStringLiteral("time[datetime]"), node);
        if (!inner.isNull()) node = inner;
    }
    for (const char* name : {"datetime", "content", "title"}) {
        const QString value = node.attribute(name);
        if (value.isEmpty()) continue;
        if (const auto date = findDate(value)) return date;
    }
    return findDate(node.text(kMaxDateText), rules.dateFormat);
}

QUrl imageOf(const ScrapeDocument& page, const ScrapeNode& item, const QString& selector) {
    if (selector.isEmpty()) return {};
    ScrapeNode node = page.first(selector, item);
    if (node.isNull()) return {};
    if (node.attribute("src").isEmpty() && node.attribute("data-src").isEmpty()) {
        const ScrapeNode inner = page.first(QStringLiteral("img"), node);
        if (!inner.isNull()) node = inner;
    }
    // Lazy loading keeps a placeholder in src.
    for (const char* name : {"data-src", "data-original", "src"}) {
        const QUrl url = page.resolve(node.attribute(name));
        if (!url.isEmpty()) return url;
    }
    return {};
}

ScrapeNode linkOf(const ScrapeDocument& page, const ScrapeNode& item, const ScrapeNode& title,
                  const QString& selector) {
    const QString anyLink = QStringLiteral("a[href]");
    if (!selector.isEmpty()) {
        const ScrapeNode chosen = page.first(selector, item);
        if (chosen.isNull() || !chosen.attribute("href").isNull()) return chosen;
        const ScrapeNode inner = page.first(anyLink, chosen);
        return inner.isNull() ? chosen.enclosingLink() : inner;
    }
    if (!title.isNull()) {
        ScrapeNode link = page.first(anyLink, title);
        if (link.isNull()) link = title.enclosingLink();
        if (!link.isNull()) return link;
    }
    const ScrapeNode link = page.first(anyLink, item);
    return link.isNull() ? item.enclosingLink() : link;
}

}  // namespace

std::optional<qint64> findDate(const QString& text, const QString& format) {
    const QString trimmed = text.trimmed().left(kMaxDateText);
    if (!format.isEmpty()) {
        const QLocale english(QLocale::English, QLocale::UnitedStates);
        // The date may be surrounded by other words, so every run of words is a candidate.
        const QStringList words = trimmed.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        const qsizetype length = format.split(QLatin1Char(' '), Qt::SkipEmptyParts).size();
        for (qsizetype i = 0; i + length <= words.size(); ++i) {
            const QString candidate = words.mid(i, length).join(QLatin1Char(' '));
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
            const QDate parsed = english.toDate(candidate, format, 2000);
#else
            QDate parsed = english.toDate(candidate, format);
            if (parsed.isValid() && parsed.year() < 2000
                && !format.contains(QLatin1String("yyyy"))) {
                parsed = parsed.addYears(100);
            }
#endif
            if (const auto date = epochOf(parsed)) return date;
        }
    }
    if (const auto date = parseFeedDate(trimmed)) return date;

    static const QRegularExpression iso(
        QStringLiteral("(?<!\\d)(\\d{4})([-/.])(\\d{1,2})\\2(\\d{1,2})(?!\\d)"));
    static const QRegularExpression monthFirst(
        QStringLiteral("\\b") + kMonth
            + QStringLiteral("\\s+(\\d{1,2})(?:st|nd|rd|th)?,?\\s+(\\d{4})\\b"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression dayFirst(
        QStringLiteral("\\b(\\d{1,2})(?:st|nd|rd|th|\\.)?\\s+") + kMonth
            + QStringLiteral(",?\\s+(\\d{4})\\b"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression numeric(
        QStringLiteral("(?<!\\d)(\\d{1,2})([-/.])(\\d{1,2})\\2(\\d{4})(?!\\d)"));

    if (const auto match = iso.match(trimmed); match.hasMatch()) {
        return epochOf(QDate(match.captured(1).toInt(), match.captured(3).toInt(),
                             match.captured(4).toInt()));
    }
    if (const auto match = monthFirst.match(trimmed); match.hasMatch()) {
        return epochOf(QDate(match.captured(3).toInt(), monthFromName(match.captured(1)),
                             match.captured(2).toInt()));
    }
    if (const auto match = dayFirst.match(trimmed); match.hasMatch()) {
        return epochOf(QDate(match.captured(3).toInt(), monthFromName(match.captured(2)),
                             match.captured(1).toInt()));
    }
    if (const auto match = numeric.match(trimmed); match.hasMatch()) {
        const int first = match.captured(1).toInt();
        const int second = match.captured(3).toInt();
        const int year = match.captured(4).toInt();
        // Dots are only used where the day comes first.
        if (first > 12 || first == second || match.captured(2) == QLatin1String(".")) {
            return epochOf(QDate(year, second, first));
        }
        if (second > 12) return epochOf(QDate(year, first, second));
    }
    return std::nullopt;
}

ScrapeResult scrapePage(const QByteArray& page, const ScrapeRules& rules, const HttpMeta& meta) {
    ScrapeResult result;
    const auto usable = [&](const char* field, const QString& selector, bool required) {
        if (selector.isEmpty() ? !required : ScrapeDocument::isValidSelector(selector)) return true;
        result.status = ScrapeResult::Status::InvalidSelector;
        result.invalidField = QLatin1String(field);
        return false;
    };
    if (!usable("item", rules.item, true) || !usable("title", rules.title, false)
        || !usable("link", rules.link, false) || !usable("summary", rules.summary, false)
        || !usable("date", rules.date, false) || !usable("image", rules.image, false)) {
        return result;
    }
    const ScrapeDocument document(page, meta.contentType, meta.finalUrl);
    if (!document.isUsable()) {
        result.status = ScrapeResult::Status::UnusablePage;
        return result;
    }
    result.feed.title = document.title();
    result.feed.siteUrl = meta.finalUrl;

    const QVector<ScrapeNode> nodes = document.all(rules.item, {}, kMaxFeedItems);
    result.matches = static_cast<int>(nodes.size());
    if (nodes.isEmpty()) {
        result.status = ScrapeResult::Status::NoMatch;
        return result;
    }
    const QUrl pageAddress = meta.finalUrl.adjusted(QUrl::RemoveFragment);
    QSet<QString> seen;
    for (const ScrapeNode& node : nodes) {
        const ScrapeNode titleNode = document.first(
            rules.title.isEmpty() ? QStringLiteral("h1, h2, h3, h4, h5, h6") : rules.title, node);
        const ScrapeNode link = linkOf(document, node, titleNode, rules.link);

        ParsedItem item;
        item.url = document.resolve(link.attribute("href"));
        item.title = titleNode.text(500);
        if (item.title.isEmpty() && rules.title.isEmpty()) {
            item.title = titleFromText(link.multilineText());
            if (item.title.isEmpty()) item.title = titleFromText(node.multilineText());
        }
        if (item.title.isEmpty()) continue;

        const ScrapeNode body =
            rules.summary.isEmpty() ? node : document.first(rules.summary, node);
        item.html = body.innerHtml();
        item.summary = body.text(kMaxSummaryLength);
        const QUrl image = imageOf(document, node, rules.image);
        if (!image.isEmpty()) {
            item.enclosures.append({image, QStringLiteral("image/*"), -1, QString()});
        }
        const std::optional<qint64> date = dateOf(document, node, rules);
        // Links that only lead back to this page would give all items one identity.
        if (item.url.isEmpty() || item.url.adjusted(QUrl::RemoveFragment) == pageAddress) {
            item.guid = articleGuid(item.url.hasFragment() ? item.url.toString() : QString(), QUrl(),
                                    item.title, QString(), date.has_value(), date.value_or(0));
        }
        finishItem(&item, date, meta.fetchedAt);
        if (seen.contains(item.guid)) continue;
        seen.insert(item.guid);
        result.feed.items.append(item);
    }
    if (result.feed.items.isEmpty()) result.status = ScrapeResult::Status::NoContent;
    return result;
}

}  // namespace tide::core
