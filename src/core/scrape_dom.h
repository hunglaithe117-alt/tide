// A parsed web page that can be searched with CSS selectors. Keeps lexbor out of other layers.
#pragma once

#include <QByteArray>
#include <QString>
#include <QUrl>
#include <QVector>

#include <memory>

namespace tide::core {

class ScrapeDocument;

// An element of a ScrapeDocument, valid as long as the document. A null node has no text, no
// attributes and no matches.
class ScrapeNode {
public:
    ScrapeNode() = default;

    bool isNull() const { return node_ == nullptr; }

    // Text on one line, whitespace collapsed.
    QString text(qsizetype maxLength = 4000) const;
    // Text with a newline for every <br> and block element.
    QString multilineText(qsizetype maxLength = 100'000) const;
    // The content as markup, unsanitized.
    QString innerHtml() const;
    // Null when absent. `name` must be lowercase ASCII.
    QString attribute(const char* name) const;
    bool hasClass(const char* name) const;
    // The nearest <a href> around or at this element.
    ScrapeNode enclosingLink() const;

private:
    friend class ScrapeDocument;
    ScrapeNode(void* node, const ScrapeDocument* document) : node_(node), document_(document) {}

    void* node_ = nullptr;
    const ScrapeDocument* document_ = nullptr;
};

class ScrapeDocument {
public:
    // The encoding comes from `contentType`, then from the page, then UTF-8.
    ScrapeDocument(const QByteArray& page, const QString& contentType, const QUrl& pageUrl);
    ~ScrapeDocument();

    ScrapeDocument(const ScrapeDocument&) = delete;
    ScrapeDocument& operator=(const ScrapeDocument&) = delete;

    // False for a page that could not be parsed or is built to make selectors slow.
    bool isUsable() const;

    // Elements inside `scope` (`scope` included) or in the whole page, in document order, without
    // duplicates. Empty for an invalid selector.
    QVector<ScrapeNode> all(const QString& selector, ScrapeNode scope = {}, int limit = 1000) const;
    ScrapeNode first(const QString& selector, ScrapeNode scope = {}) const;

    // Absolute http(s) URL, or an empty one.
    QUrl resolve(const QString& reference) const;
    QString title() const;

    static bool isValidSelector(const QString& selector);

private:
    friend class ScrapeNode;
    struct Private;
    std::unique_ptr<Private> d_;
};

}  // namespace tide::core
