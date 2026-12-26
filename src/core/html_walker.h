// The allowlist walk over a parsed document. HtmlSanitizer uses it as is; the reader transform
// overrides single elements, so its output passes the same checks.
#pragma once

#include <QSet>
#include <QString>
#include <QUrl>
#include <QVector>

#include <optional>

#include "core/html_dom.h"
#include "core/html_writer.h"

namespace tide::core::html {

struct ImageAttributes {
    QUrl source;  // Empty when there was no usable src.
    QString alt;
    QString title;
    int width = 0;  // 0 when absent or out of range.
    int height = 0;
    bool trackingPixel = false;
};

ImageAttributes readImage(lxb_dom_node_t* image, const QUrl& base);

class AllowlistWalker {
public:
    explicit AllowlistWalker(QUrl base) : base_(std::move(base)) {}
    virtual ~AllowlistWalker() = default;

    AllowlistWalker(const AllowlistWalker&) = delete;
    AllowlistWalker& operator=(const AllowlistWalker&) = delete;

    // Writes the children of `root`. Returns false when the output limit cut the document short.
    // May move <caption> nodes inside the document.
    bool walk(lxb_dom_node_t* root);

    HtmlWriter& writer() { return writer_; }
    QVector<QUrl> takeImageUrls() { return std::move(imageUrls_); }

protected:
    // Returns true when the element and its children have been dealt with.
    virtual bool replace(lxb_dom_node_t* element);

    const QUrl& base() const { return base_; }

private:
    // Attributes for an allowed element, or nullopt when it carries nothing worth keeping.
    std::optional<QString> attributesFor(lxb_dom_node_t* element);
    std::optional<QString> imageAttributes(lxb_dom_node_t* image);
    std::optional<QString> sourceAttributes(lxb_dom_node_t* source) const;
    QString mediaAttributes(lxb_dom_node_t* media);
    void recordImage(const QUrl& url);

    QUrl base_;
    HtmlWriter writer_;
    QVector<QUrl> imageUrls_;
    QSet<QUrl> seenImages_;
};

}  // namespace tide::core::html
