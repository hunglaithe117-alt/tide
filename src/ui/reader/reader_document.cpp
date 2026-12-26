#include "ui/reader/reader_document.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QFontDatabase>
#include <QLocale>
#include <QMimeDatabase>

namespace tide::ui {
namespace {

// A context of its own, spelled so that lupdate finds the strings.
struct Text {
    Q_DECLARE_TR_FUNCTIONS(ReaderDocument)
};

QString metaLine(const ReaderPage& page) {
    QStringList parts;
    if (!page.feedTitle.isEmpty()) {
        parts.append(QStringLiteral("<b>%1</b>").arg(page.feedTitle.toHtmlEscaped()));
    }
    // Many feeds repeat their own name as the author.
    if (!page.author.isEmpty() && page.author != page.feedTitle) {
        parts.append(page.author.toHtmlEscaped());
    }
    if (page.publishedAt > 0) {
        const QDateTime date = QDateTime::fromSecsSinceEpoch(page.publishedAt);
        parts.append(QLocale().toString(date.date(), QLocale::LongFormat).toHtmlEscaped()
                     + QStringLiteral(", ")
                     + QLocale().toString(date.time(), QLocale::ShortFormat).toHtmlEscaped());
    }
    return parts.join(QStringLiteral(" &nbsp;·&nbsp; "));
}

QString typeName(const Enclosure& enclosure) {
    const QMimeDatabase database;
    const QString mime = enclosure.mime.section(u';', 0, 0).trimmed();
    QMimeType type = database.mimeTypeForName(mime);
    if (!type.isValid() || type.isDefault()) {
        type = database.mimeTypeForFile(QUrl(enclosure.url).path(), QMimeDatabase::MatchExtension);
    }
    if (type.isValid() && !type.isDefault()) return type.comment();
    return mime.isEmpty() ? Text::tr("File") : mime;
}

QString enclosureList(const ReaderPage& page) {
    QString rows;
    for (const Enclosure& enclosure : page.enclosures) {
        const QUrl url(enclosure.url);
        if (!isOpenableLink(url)) continue;
        const QString href = QString::fromLatin1(url.toEncoded()).toHtmlEscaped();
        // The article already shows this file.
        if (page.bodyHtml.contains(u'"' + href + u'"')) continue;
        QString title = enclosure.title.trimmed();
        if (title.isEmpty()) title = url.fileName();
        if (title.isEmpty()) title = url.host();
        QString detail = typeName(enclosure);
        if (enclosure.byteLength > 0) {
            detail += QStringLiteral(", ")
                      + QLocale().formattedDataSize(enclosure.byteLength, 1,
                                                    QLocale::DataSizeTraditionalFormat);
        }
        rows += QStringLiteral("<p class=\"attachment\"><a href=\"%1\">%2</a>"
                               " <span class=\"detail\">&nbsp;%3</span></p>")
                    .arg(href, title.toHtmlEscaped(), detail.toHtmlEscaped());
    }
    if (rows.isEmpty()) return {};
    return QStringLiteral("<h4>%1</h4>").arg(Text::tr("Attachments").toHtmlEscaped()) + rows;
}

}  // namespace

// Qt's rich text knows only part of CSS: no borders or padding on blocks. ArticleBrowser paints
// what is missing.
QString readerStyleSheet(const ReaderStyle& style) {
    const Theme& theme = style.theme;
    const auto px = [&](double factor) {
        return QString::number(qRound(style.fontSizePx * factor)) + QStringLiteral("px");
    };
    QString sheet = QStringLiteral(R"(
body { color: @text; }
a { color: @accent; text-decoration: underline; }
h1 { font-size: @h1; font-weight: 700; margin-top: 22px; margin-bottom: 10px; }
h2 { font-size: @h2; font-weight: 700; margin-top: 24px; margin-bottom: 8px; }
h3 { font-size: @h3; font-weight: 700; margin-top: 20px; margin-bottom: 6px; }
h4, h5, h6 { font-size: @h4; font-weight: 700; margin-top: 18px; margin-bottom: 6px; }
p { margin-top: 0px; margin-bottom: 14px; }
li { margin-bottom: 5px; }
blockquote { color: @muted; }
figcaption { color: @muted; font-size: @small; }
pre, code { font-family: "@mono"; font-size: @code; }
code { background-color: @raised; }
th { font-weight: 700; background-color: @raised; }
mark { background-color: @selection; color: @text; }
.title { font-size: @title; font-weight: 700; margin-top: 4px; margin-bottom: 8px; }
.meta { color: @muted; font-size: @small; margin-bottom: 4px; }
.lead { margin-bottom: 22px; }
.detail, .empty, .media-card__title { color: @muted; }
.attachment { margin-bottom: 6px; }
)");
    const QString mono = QFontDatabase::systemFont(QFontDatabase::FixedFont).family();
    const QVector<QPair<QString, QString>> tokens{
        {QStringLiteral("@selection"), theme.selection.name()},
        {QStringLiteral("@accent"), theme.accent.name()},
        {QStringLiteral("@raised"), theme.raised.name()},
        {QStringLiteral("@muted"), theme.muted.name()},
        {QStringLiteral("@title"), px(1.8)},
        {QStringLiteral("@small"), px(0.88)},
        {QStringLiteral("@text"), theme.text.name()},
        {QStringLiteral("@mono"), mono},
        {QStringLiteral("@code"), px(0.9)},
        {QStringLiteral("@h1"), px(1.5)},
        {QStringLiteral("@h2"), px(1.35)},
        {QStringLiteral("@h3"), px(1.18)},
        {QStringLiteral("@h4"), px(1.0)},
    };
    for (const auto& [token, value] : tokens) sheet.replace(token, value);
    return sheet;
}

QString readerPageHtml(const ReaderPage& page) {
    const QString title = page.title.isEmpty() ? Text::tr("Untitled post") : page.title;
    QStringList header{metaLine(page)};
    if (!page.tags.isEmpty()) {
        header.append(Text::tr("Tags: %1").arg(page.tags.join(QStringLiteral(", "))).toHtmlEscaped());
    }
    header.removeAll(QString());
    // Not chained arg() calls: the texts may contain "%1" themselves.
    QString html = QStringLiteral("<body><p class=\"title\">") + title.toHtmlEscaped()
                   + QStringLiteral("</p>");
    for (qsizetype i = 0; i < header.size(); ++i) {
        html += i + 1 == header.size() ? QStringLiteral("<p class=\"meta lead\">")
                                       : QStringLiteral("<p class=\"meta\">");
        html += header.at(i) + QStringLiteral("</p>");
    }
    if (page.bodyHtml.isEmpty()) {
        html += QStringLiteral("<p class=\"empty\">")
                + Text::tr("This post has no text. Open it in the browser to read it.").toHtmlEscaped()
                + QStringLiteral("</p>");
    } else {
        html += page.bodyHtml;
    }
    return html + enclosureList(page) + QStringLiteral("</body>");
}

bool isOpenableLink(const QUrl& url) {
    if (!url.isValid()) return false;
    const QString scheme = url.scheme().toLower();
    if (scheme == QLatin1String("mailto")) return url.path().contains(u'@');
    return (scheme == QLatin1String("http") || scheme == QLatin1String("https"))
           && !url.host().isEmpty();
}

QString linkForDisplay(const QUrl& url) {
    const QString text = QString::fromLatin1(url.toEncoded());
    QString wrapped;
    wrapped.reserve(text.size() * 2);
    for (const QChar c : text) {
        wrapped += c;
        wrapped += QChar(0x200B);
    }
    return wrapped;
}

}  // namespace tide::ui
