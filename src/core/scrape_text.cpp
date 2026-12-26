#include "core/scrape_text.h"

#include <QRegularExpression>

#include "core/xml_text.h"

namespace tide::core {
namespace {

constexpr qsizetype kMaxTitleLength = 100;
constexpr qsizetype kMaxTextLength = 1024 * 1024;

}  // namespace

QString titleFromText(const QString& text) {
    const QString trimmed = text.left(4000).trimmed();
    const QString line = collapseWhitespace(trimmed.section(QLatin1Char('\n'), 0, 0));
    if (line.size() <= kMaxTitleLength) return line;
    QString cut = collapseWhitespace(line, kMaxTitleLength - 1);
    const qsizetype space = cut.lastIndexOf(QLatin1Char(' '));
    // Some scripts have no spaces, and one long word should not vanish.
    if (space > kMaxTitleLength / 2) cut.truncate(space);
    return cut + QChar(0x2026);
}

QString linkedTextHtml(const QString& text) {
    // Runs on escaped text, so an escaped quote or bracket ends the address like a real one would.
    static const QRegularExpression address(QStringLiteral(
        "https?://(?:(?!&quot;|&lt;|&gt;|&#39;)[^\\s<])*(?<![.,;:!?)\\]'])"));
    const QString html = plainTextToHtml(text.left(kMaxTextLength));
    QString linked;
    qsizetype position = 0;
    auto matches = address.globalMatch(html);
    while (matches.hasNext()) {
        const QRegularExpressionMatch match = matches.next();
        linked += QStringView(html).mid(position, match.capturedStart() - position);
        const QStringView url = match.capturedView();
        linked += QLatin1String("<a href=\"");
        linked += url;
        linked += QLatin1String("\">");
        linked += url;
        linked += QLatin1String("</a>");
        position = match.capturedEnd();
    }
    linked += QStringView(html).mid(position);
    return linked;
}

}  // namespace tide::core
