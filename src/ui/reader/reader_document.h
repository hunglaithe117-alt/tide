// Builds the HTML page the reader shows around an article body, and checks links. Pure functions.
#pragma once

#include <QColor>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVector>

#include "core/types.h"
#include "ui/theme.h"

namespace tide::ui {

struct ReaderStyle {
    Theme theme = Theme::light();
    QString fontFamily;  // Empty or "-apple-system" for the system font.
    int fontSizePx = 15;
    double lineHeight = 1.55;
    int maxWidthPx = 720;
};

struct ReaderPage {
    QString title;
    QString feedTitle;
    QString author;
    qint64 publishedAt = 0;
    QStringList tags;
    QString bodyHtml;  // Output of core::prepareHtmlForTextBrowser; everything else is plain text.
    QVector<Enclosure> enclosures;
};

QString readerStyleSheet(const ReaderStyle& style);
QString readerPageHtml(const ReaderPage& page);

// The only links the app opens: http and https with a host, and mailto with an address.
bool isOpenableLink(const QUrl& url);
// The exact address, with international host names in their ASCII form so that look-alike letters
// show, and with zero-width break points so that a long one wraps.
QString linkForDisplay(const QUrl& url);

}  // namespace tide::ui
