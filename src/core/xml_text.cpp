#include "core/xml_text.h"

#include <QChar>
#include <QLatin1String>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>

#include <libxml/HTMLparser.h>

namespace tide::core {
namespace {

constexpr qsizetype kMaxEntityName = 32;

bool isAsciiLetter(QChar character) {
    const char16_t code = character.unicode();
    return (code >= u'a' && code <= u'z') || (code >= u'A' && code <= u'Z');
}

// Index of the '>' that closes the tag opened at `start`, or -1. A '>' inside a quoted attribute
// value does not count unless the quote is never closed.
qsizetype tagEnd(QStringView html, qsizetype start) {
    qsizetype at = start + 1;
    while (at < html.size()) {
        const QChar character = html.at(at);
        if (character == QLatin1Char('>')) return at;
        if (character == QLatin1Char('"') || character == QLatin1Char('\'')) {
            const qsizetype closing = html.indexOf(character, at + 1);
            if (closing < 0) return html.indexOf(QLatin1Char('>'), at);
            at = closing;
        }
        ++at;
    }
    return -1;
}

QString tagName(QStringView html, qsizetype start) {
    qsizetype begin = start + 1;
    if (begin < html.size() && html.at(begin) == QLatin1Char('/')) ++begin;
    qsizetype end = begin;
    while (end < html.size() && end - begin < 16 &&
           (isAsciiLetter(html.at(end)) || html.at(end).isDigit())) {
        ++end;
    }
    return html.mid(begin, end - begin).toString().toLower();
}

const QSet<QString>& inlineTags() {
    static const QSet<QString> tags{
        QStringLiteral("a"),     QStringLiteral("abbr"), QStringLiteral("b"),
        QStringLiteral("bdi"),   QStringLiteral("cite"), QStringLiteral("code"),
        QStringLiteral("del"),   QStringLiteral("em"),   QStringLiteral("font"),
        QStringLiteral("i"),     QStringLiteral("ins"),  QStringLiteral("kbd"),
        QStringLiteral("mark"),  QStringLiteral("q"),    QStringLiteral("s"),
        QStringLiteral("small"), QStringLiteral("span"), QStringLiteral("strong"),
        QStringLiteral("sub"),   QStringLiteral("sup"),  QStringLiteral("tt"),
        QStringLiteral("u"),     QStringLiteral("wbr")};
    return tags;
}

// Collects collapsed text and stops at a length limit, so a summary never costs more than its
// own size.
class TextCollector {
public:
    explicit TextCollector(qsizetype limit) : limit_(limit) {}

    bool full() const { return limit_ >= 0 && out_.size() >= limit_; }

    void separator() { separatorPending_ = !out_.isEmpty(); }

    void append(QStringView text) {
        for (const QChar character : text) {
            if (full()) return;
            if (character.isSpace()) {
                separator();
                continue;
            }
            if (character.category() == QChar::Other_Control) continue;
            if (separatorPending_) {
                out_.append(QLatin1Char(' '));
                separatorPending_ = false;
                if (full()) return;
            }
            out_.append(character);
        }
    }

    QString take() {
        if (!out_.isEmpty() && out_.back().isHighSurrogate()) out_.chop(1);
        while (out_.endsWith(QLatin1Char(' '))) out_.chop(1);
        return std::move(out_);
    }

private:
    qsizetype limit_;
    QString out_;
    bool separatorPending_ = false;
};

QString codePointToString(uint code) {
    // Browsers read the C1 range as windows-1252, and feeds rely on it ("&#146;").
    static constexpr char16_t kWindows1252[32] = {
        0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
        0x2039, 0x0152, 0x008D, 0x017D, 0x008F, 0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
        0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178};
    if (code >= 0x80 && code <= 0x9F) return QString(QChar(kWindows1252[code - 0x80]));
    if (code == 0 || code > QChar::LastValidCodePoint || QChar::isSurrogate(code)) {
        return QString(QChar(QChar::ReplacementCharacter));
    }
    const char32_t character = code;
    return QString::fromUcs4(&character, 1);
}

}  // namespace

QString decodeEntityName(QStringView name) {
    if (name.isEmpty() || name.size() > kMaxEntityName) return QString();
    if (name.at(0) == QLatin1Char('#')) {
        const bool hex = name.size() > 1 && name.at(1).toLower() == QLatin1Char('x');
        const QStringView digits = name.mid(hex ? 2 : 1);
        // toUInt() also accepts a sign and surrounding spaces.
        for (const QChar digit : digits) {
            if (!isAsciiLetter(digit) && (digit < QLatin1Char('0') || digit > QLatin1Char('9'))) {
                return QString();
            }
        }
        bool ok = false;
        const uint code = digits.toUInt(&ok, hex ? 16 : 10);
        return ok ? codePointToString(code) : QString();
    }
    if (name == QLatin1String("apos")) return QStringLiteral("'");
    const QByteArray utf8 = name.toUtf8();
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif
    const htmlEntityDesc* entity =
        htmlEntityLookup(reinterpret_cast<const xmlChar*>(utf8.constData()));
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
    return entity == nullptr ? QString() : codePointToString(entity->value);
}

QString decodeHtmlEntities(const QString& text) {
    qsizetype ampersand = text.indexOf(QLatin1Char('&'));
    if (ampersand < 0) return text;
    QString out;
    out.reserve(text.size());
    qsizetype position = 0;
    while (ampersand >= 0) {
        const QStringView window = QStringView(text).mid(ampersand + 1, kMaxEntityName + 1);
        const qsizetype length = window.indexOf(QLatin1Char(';'));
        const QString decoded = length > 0 ? decodeEntityName(window.left(length)) : QString();
        if (!decoded.isEmpty()) {
            out.append(QStringView(text).mid(position, ampersand - position));
            out.append(decoded);
            position = ampersand + length + 2;
        }
        ampersand = text.indexOf(QLatin1Char('&'), qMax(position, ampersand + 1));
    }
    out.append(QStringView(text).mid(position));
    return out;
}

QString collapseWhitespace(const QString& text, qsizetype maxLength) {
    TextCollector collector(maxLength);
    collector.append(text);
    return collector.take();
}

QString htmlToPlainText(const QString& html, qsizetype maxLength) {
    TextCollector collector(maxLength);
    const QStringView view(html);
    qsizetype position = 0;
    while (position < view.size() && !collector.full()) {
        qsizetype open = view.indexOf(QLatin1Char('<'), position);
        if (open < 0) open = view.size();
        if (open > position) {
            collector.append(decodeHtmlEntities(view.mid(position, open - position).toString()));
            position = open;
            continue;
        }
        const QChar next = open + 1 < view.size() ? view.at(open + 1) : QChar(u' ');
        if (!isAsciiLetter(next) && next != QLatin1Char('/') && next != QLatin1Char('!') &&
            next != QLatin1Char('?')) {
            collector.append(view.mid(open, 1));
            position = open + 1;
            continue;
        }
        if (view.mid(open).startsWith(QLatin1String("<!--"))) {
            const qsizetype end = view.indexOf(QLatin1String("-->"), open + 4);
            if (end < 0) break;
            position = end + 3;
            continue;
        }
        const qsizetype end = tagEnd(view, open);
        if (end < 0) break;
        const QString name = tagName(view, open);
        position = end + 1;
        if (!inlineTags().contains(name)) collector.separator();
        if (next != QLatin1Char('/') &&
            (name == QLatin1String("script") || name == QLatin1String("style"))) {
            const qsizetype close =
                view.indexOf(QString(QLatin1String("</") + name), position, Qt::CaseInsensitive);
            if (close < 0) break;
            position = close;
        }
    }
    return collector.take();
}

QString ambiguousTitleToText(const QString& title) {
    QString stripped;
    stripped.reserve(title.size());
    const QStringView view(title);
    qsizetype position = 0;
    while (position < view.size()) {
        const qsizetype open = view.indexOf(QLatin1Char('<'), position);
        if (open < 0) break;
        const QString name = tagName(view, open);
        const bool lineBreak = name == QLatin1String("br") || name == QLatin1String("p");
        // The end is only searched for real markup, which keeps this linear for a title made of
        // nothing but '<'.
        const bool markup =
            lineBreak || name == QLatin1String("img") || inlineTags().contains(name);
        const qsizetype end = markup ? tagEnd(view, open) : open;
        if (end < 0) break;
        stripped.append(view.mid(position, open - position));
        if (!markup) stripped.append(QLatin1Char('<'));
        if (lineBreak) stripped.append(QLatin1Char(' '));
        position = end + 1;
    }
    stripped.append(view.mid(position));
    return collapseWhitespace(decodeHtmlEntities(stripped));
}

QString plainTextToHtml(const QString& text) {
    static const QRegularExpression blankLine(QStringLiteral("\\n[ \\t]*\\n\\s*"));
    QString normalized = text;
    normalized.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    normalized.remove(QChar(u'\0'));
    QString html;
    const QStringList paragraphs = normalized.trimmed().split(blankLine, Qt::SkipEmptyParts);
    for (const QString& paragraph : paragraphs) {
        QString escaped = paragraph.toHtmlEscaped();
        escaped.replace(QLatin1Char('\n'), QLatin1String("<br>"));
        html.append(QLatin1String("<p>") + escaped + QLatin1String("</p>"));
    }
    return html;
}

}  // namespace tide::core
