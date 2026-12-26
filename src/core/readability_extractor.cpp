#include "core/readability_extractor.h"

#include <QByteArray>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>

#include <algorithm>

#include "core/html_dom.h"

namespace tide::core {
namespace {

namespace scoring {
constexpr double kArticleBase = 15.0;
constexpr double kMainBase = 15.0;
constexpr double kDivBase = 5.0;
constexpr qsizetype kMinParagraphChars = 25;
constexpr double kCharsPerPoint = 100.0;
constexpr double kMaxLengthPoints = 3.0;
constexpr int kMinAcceptedWords = 60;
}  // namespace scoring

bool isBoilerplateTag(lxb_tag_id_t tag) {
    switch (tag) {
        case LXB_TAG_NAV:
        case LXB_TAG_HEADER:
        case LXB_TAG_FOOTER:
        case LXB_TAG_ASIDE:
        case LXB_TAG_SCRIPT:
        case LXB_TAG_STYLE:
        case LXB_TAG_FORM:
        case LXB_TAG_NOSCRIPT:
        case LXB_TAG_TEMPLATE:
        case LXB_TAG_IFRAME:
        case LXB_TAG_SVG:
            return true;
        default:
            return false;
    }
}

// Whole words of a class or id, so "ad" matches "ad-slot" but not "header" or "download".
bool isBoilerplateWord(const QString& word) {
    static const QSet<QString> kWords{QStringLiteral("ad"),         QStringLiteral("ads"),
                                      QStringLiteral("advert"),     QStringLiteral("adverts"),
                                      QStringLiteral("adsense"),    QStringLiteral("advertisement"),
                                      QStringLiteral("sponsor"),    QStringLiteral("sponsored"),
                                      QStringLiteral("promo"),      QStringLiteral("share"),
                                      QStringLiteral("sharing"),    QStringLiteral("social"),
                                      QStringLiteral("comment"),    QStringLiteral("comments"),
                                      QStringLiteral("disqus"),     QStringLiteral("sidebar"),
                                      QStringLiteral("related"),    QStringLiteral("newsletter"),
                                      QStringLiteral("breadcrumb"), QStringLiteral("breadcrumbs"),
                                      QStringLiteral("pagination")};
    return kWords.contains(word);
}

// "has-sidebar" and "comments-open" describe a container's state, not what it is. Layout classes
// like these sit on the element that holds the whole article.
bool isStateWord(const QString& word) {
    static const QSet<QString> kWords{QStringLiteral("has"),     QStringLiteral("with"),
                                      QStringLiteral("no"),      QStringLiteral("without"),
                                      QStringLiteral("open"),    QStringLiteral("closed"),
                                      QStringLiteral("enabled"), QStringLiteral("disabled")};
    return kWords.contains(word);
}

bool hasBoilerplateName(lxb_dom_node_t* element) {
    static const QRegularExpression kSeparators(QStringLiteral("[^a-z0-9]+"));
    static const QRegularExpression kCamelHump(QStringLiteral("([a-z0-9])([A-Z])"));

    const QString names = html::attribute(element, "class") + u' ' + html::attribute(element, "id");
    const QStringList list = names.simplified().split(u' ', Qt::SkipEmptyParts);
    for (QString name : list) {
        name.replace(kCamelHump, QStringLiteral("\\1-\\2"));
        const QStringList words = name.toLower().split(kSeparators, Qt::SkipEmptyParts);
        if (std::any_of(words.cbegin(), words.cend(), isBoilerplateWord) &&
            std::none_of(words.cbegin(), words.cend(), isStateWord)) {
            return true;
        }
    }
    return false;
}

bool isHidden(lxb_dom_node_t* element) {
    if (html::hasAttribute(element, "hidden") ||
        html::attribute(element, "aria-hidden").trimmed().toLower() == QLatin1String("true")) {
        return true;
    }
    QString style = html::attribute(element, "style").toLower();
    style.remove(u' ');
    return style.contains(QLatin1String("display:none")) ||
           style.contains(QLatin1String("visibility:hidden"));
}

bool isBoilerplate(lxb_dom_node_t* element) {
    const lxb_tag_id_t tag = element->local_name;
    if (tag == LXB_TAG_HTML || tag == LXB_TAG_BODY) {
        return false;
    }
    return isBoilerplateTag(tag) || isHidden(element) ||
           (tag != LXB_TAG_MAIN && hasBoilerplateName(element));
}

// Pages that load images on scroll keep the real URL in a data attribute.
void restoreLazyImage(lxb_dom_node_t* image) {
    const auto copy = [image](const char* from, const char* to) {
        const QByteArray value = html::attribute(image, from).toUtf8();
        if (value.isEmpty()) {
            return false;
        }
        lxb_dom_element_set_attribute(lxb_dom_interface_element(image),
                                      reinterpret_cast<const lxb_char_t*>(to), qstrlen(to),
                                      reinterpret_cast<const lxb_char_t*>(value.constData()),
                                      static_cast<size_t>(value.size()));
        return true;
    };
    const QString source = html::attribute(image, "src").trimmed();
    if (source.isEmpty() || source.startsWith(QLatin1String("data:"), Qt::CaseInsensitive)) {
        for (const char* name : {"data-src", "data-lazy-src", "data-original"}) {
            if (copy(name, "src")) {
                break;
            }
        }
    }
    if (html::attribute(image, "srcset").trimmed().isEmpty()) {
        copy("data-srcset", "srcset");
    }
}

void stripBoilerplate(lxb_dom_node_t* body) {
    lxb_dom_node_t* node = body;
    while (node != nullptr) {
        if (!html::isElement(node)) {
            const bool remove = !html::isText(node);
            lxb_dom_node_t* next = html::nextNode(node, body);
            if (remove) {
                lxb_dom_node_remove_wo_events(node);
            }
            node = next;
            continue;
        }
        // Syntax highlighters use classes such as "comment" inside code samples.
        if (node->local_name == LXB_TAG_PRE || node->local_name == LXB_TAG_CODE) {
            node = html::nextNodeSkippingChildren(node, body);
            continue;
        }
        if (isBoilerplate(node)) {
            lxb_dom_node_t* next = html::nextNodeSkippingChildren(node, body);
            lxb_dom_node_remove_wo_events(node);
            node = next;
            continue;
        }
        if (html::isHtmlTag(node, LXB_TAG_IMG)) {
            restoreLazyImage(node);
        }
        node = html::nextNode(node, body);
    }
}

// Totals over an element's subtree.
struct Totals {
    qsizetype text = 0;
    qsizetype linkText = 0;
    qsizetype commas = 0;
    double paragraphs = 0.0;
};

bool isCandidateTag(lxb_tag_id_t tag) {
    return tag == LXB_TAG_ARTICLE || tag == LXB_TAG_MAIN || tag == LXB_TAG_SECTION ||
           tag == LXB_TAG_DIV;
}

double baseScore(lxb_tag_id_t tag) {
    switch (tag) {
        case LXB_TAG_ARTICLE:
            return scoring::kArticleBase;
        case LXB_TAG_MAIN:
            return scoring::kMainBase;
        case LXB_TAG_DIV:
            return scoring::kDivBase;
        default:
            return 0.0;
    }
}

double paragraphScore(const Totals& totals) {
    if (totals.text < scoring::kMinParagraphChars) {
        return 0.0;
    }
    return 1.0 + static_cast<double>(totals.commas) +
           std::min(static_cast<double>(totals.text) / scoring::kCharsPerPoint,
                    scoring::kMaxLengthPoints);
}

void addText(const QString& raw, bool insideLink, Totals* totals) {
    const QString text = raw.simplified();
    totals->text += text.size();
    totals->linkText += insideLink ? text.size() : 0;
    for (const QChar c : text) {
        // Latin, CJK and Arabic commas.
        if (c == u',' || c == u'\u3001' || c == u'\uFF0C' || c == u'\u060C') {
            ++totals->commas;
        }
    }
}

// One post-order pass. Children finish before their parent, so on a tie the innermost container
// wins and the wrappers around it lose.
lxb_dom_node_t* scoreCandidates(lxb_dom_node_t* body) {
    lxb_dom_node_t* best = nullptr;
    double bestScore = 0.0;
    int linkDepth = 0;
    QVector<Totals> stack{Totals{}};

    const auto finish = [&](lxb_dom_node_t* element) {
        Totals totals = stack.takeLast();
        const lxb_tag_id_t tag = element->local_name;
        if (tag == LXB_TAG_A) {
            --linkDepth;
        }
        if (tag == LXB_TAG_P) {
            totals.paragraphs += paragraphScore(totals);
        }
        if (isCandidateTag(tag) && totals.paragraphs > 0.0) {
            const double linkDensity =
                static_cast<double>(totals.linkText) / static_cast<double>(totals.text);
            const double score = (baseScore(tag) + totals.paragraphs) * (1.0 - linkDensity);
            if (score > bestScore) {
                bestScore = score;
                best = element;
            }
        }
        // Old pages put their paragraphs straight into <body>.
        if (element == body && best == nullptr && totals.paragraphs > 0.0) {
            best = body;
        }
        if (!stack.isEmpty()) {
            Totals& parent = stack.last();
            parent.text += totals.text;
            parent.linkText += totals.linkText;
            parent.commas += totals.commas;
            parent.paragraphs += totals.paragraphs;
        }
    };

    lxb_dom_node_t* node = body->first_child;
    while (node != nullptr) {
        if (html::isText(node)) {
            addText(html::textOf(node), linkDepth > 0, &stack.last());
        } else if (html::isElement(node)) {
            stack.append(Totals{});
            if (node->local_name == LXB_TAG_A) {
                ++linkDepth;
            }
            if (node->first_child != nullptr) {
                node = node->first_child;
                continue;
            }
            finish(node);
        }
        while (node != body && node->next == nullptr) {
            node = node->parent;
            finish(node);
        }
        if (node == body) {
            break;
        }
        node = node->next;
    }
    return best;
}

lxb_status_t appendChunk(const lxb_char_t* data, size_t length, void* context) {
    static_cast<QByteArray*>(context)->append(reinterpret_cast<const char*>(data),
                                              static_cast<qsizetype>(length));
    return LXB_STATUS_OK;
}

}  // namespace

ReadabilityResult ReadabilityExtractor::extract(const QString& pageHtml, const QUrl& articleUrl) {
    ReadabilityResult result;
    const html::Document document(pageHtml, html::ParseMode::Document);
    lxb_dom_node_t* body = document.body();
    if (body == nullptr) {
        result.error = QStringLiteral("The page has no body");
        return result;
    }
    const QUrl base = html::documentBase(document.root(), articleUrl);

    stripBoilerplate(body);
    lxb_dom_node_t* best = scoreCandidates(body);
    if (best == nullptr) {
        result.error = QStringLiteral("No article text found on the page");
        return result;
    }

    QByteArray extracted;
    if (lxb_html_serialize_deep_cb(best, appendChunk, &extracted) != LXB_STATUS_OK) {
        result.error = QStringLiteral("The article could not be read from the page");
        return result;
    }
    // Page markup is as untrusted as a feed body and takes the same path.
    result.content = HtmlSanitizer::sanitize(QString::fromUtf8(extracted), base);
    result.content.truncated = result.content.truncated || document.truncated();
    result.error = result.content.error;
    result.ok = result.error.isEmpty() && result.content.wordCount > 0;
    if (!result.ok && result.error.isEmpty()) {
        result.error = QStringLiteral("No article text found on the page");
    }
    return result;
}

bool ReadabilityExtractor::isImprovement(int extractedWords, int originalWords) {
    // Integer form of extracted >= original * 1.3.
    return extractedWords >= scoring::kMinAcceptedWords &&
           static_cast<qint64>(extractedWords) * 10 >= static_cast<qint64>(originalWords) * 13;
}

}  // namespace tide::core
