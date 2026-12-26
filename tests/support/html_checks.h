// Checks on sanitized HTML that do not rely on the code under test.
#pragma once

#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QString>
#include <QStringList>

namespace tide::test {

// Returns the first violation of the output contract, or an empty string. Text and attribute
// values must be escaped, so every '<' starts a tag, and each tag is matched against an allowlist
// written out here independently.
inline QString firstUnsafeMarkup(const QString& html) {
    static const QHash<QString, QStringList> kAllowed = [] {
        QHash<QString, QStringList> table;
        const QString plain = QStringLiteral(
            "p br figure figcaption strong em b i u s del ins mark blockquote pre code ul ol li "
            "dl dt dd h1 h2 h3 h4 h5 h6 table thead tbody tfoot tr hr span div sub sup picture");
        for (const QString& tag : plain.split(u' ')) table.insert(tag, {});
        const auto add = [&table](const char* tag, const char* attributes) {
            table.insert(QString::fromLatin1(tag), QString::fromLatin1(attributes).split(u' '));
        };
        add("a", "href title rel");
        add("img", "src srcset alt title width height");
        add("source", "src srcset type media");
        add("video", "src poster title");
        add("audio", "src poster title");
        add("td", "colspan rowspan");
        add("th", "colspan rowspan");
        return table;
    }();
    static const QRegularExpression kTag(
        QStringLiteral("\\A<(/?)([a-z0-9]+)((?: [a-z]+=\"[^\"<>']*\")*)>"));
    static const QRegularExpression kAttribute(QStringLiteral(" ([a-z]+)=\"([^\"]*)\""));

    for (qsizetype at = html.indexOf(u'<'); at >= 0; at = html.indexOf(u'<', at + 1)) {
        const qsizetype end = html.indexOf(u'>', at);
        if (end < 0) return QStringLiteral("unterminated tag");
        const QString tag = html.mid(at, end + 1 - at);
        const auto match = kTag.match(tag);
        if (!match.hasMatch()) return QStringLiteral("malformed: ") + tag;
        const QString name = match.captured(2);
        if (!kAllowed.contains(name)) return QStringLiteral("tag: ") + tag;
        if (name == u"a" && match.captured(1).isEmpty() &&
            !tag.contains(QLatin1String(" rel=\"noopener noreferrer\""))) {
            return QStringLiteral("no rel: ") + tag;
        }
        auto attributes = kAttribute.globalMatch(match.captured(3));
        while (attributes.hasNext()) {
            const auto attribute = attributes.next();
            const QString key = attribute.captured(1);
            const QString value = attribute.captured(2);
            if (!kAllowed.value(name).contains(key)) return QStringLiteral("attribute: ") + tag;
            const bool web = value.startsWith(QLatin1String("http://")) ||
                             value.startsWith(QLatin1String("https://"));
            if ((key == u"src" || key == u"poster") && !web) return QStringLiteral("url: ") + tag;
            if (key == u"href" && !web && !value.startsWith(QLatin1String("mailto:"))) {
                return QStringLiteral("url: ") + tag;
            }
            if (key == u"srcset") {
                for (const QString& candidate : value.split(QStringLiteral(", "))) {
                    if (!candidate.startsWith(QLatin1String("http://")) &&
                        !candidate.startsWith(QLatin1String("https://"))) {
                        return QStringLiteral("srcset: ") + tag;
                    }
                }
            }
        }
        at = end;
    }
    return {};
}

}  // namespace tide::test
