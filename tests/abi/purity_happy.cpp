// Uses every library the core layer depends on, so a library missing from the build shows up
// as a link error here.
#include <QString>

#include <lexbor/html/html.h>
#include <libxml/parser.h>
#include <spdlog/spdlog.h>

#include "core/url.h"

int main() {
    xmlInitParser();
    spdlog::set_level(spdlog::level::info);

    lxb_html_document_t* document = lxb_html_document_create();
    const bool lexborLinked = document != nullptr;
    if (document != nullptr) {
        lxb_html_document_destroy(document);
    }

    const bool coreLinked = tide::core::canonicalUrlKey(QStringLiteral("https://example.com/"))
                          == QStringLiteral("https://example.com/");
    return (lexborLinked && coreLinked) ? 0 : 1;
}
