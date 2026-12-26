#include <cstddef>
#include <cstdint>

#include "core/html_sanitizer.h"
#include "core/reader_html.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const QUrl base(QStringLiteral("https://example.com/post"));
    const QString html = QString::fromUtf8(reinterpret_cast<const char*>(data),
                                           static_cast<qsizetype>(size));
    const tide::core::SanitizeResult result = tide::core::HtmlSanitizer::sanitize(html, base);
    if (result.sanitizedHtml.contains(QLatin1String("<script"), Qt::CaseInsensitive)) {
        __builtin_trap();
    }
    tide::core::prepareHtmlForTextBrowser(result.sanitizedHtml, base);
    return 0;
}
