#include "core/reader_html.h"

#include <QSet>
#include <QUrlQuery>

#include "core/html_dom.h"
#include "core/html_url.h"
#include "core/html_walker.h"

namespace tide::core {
namespace {

using html::attributeText;
using html::encodedUrl;
using html::escapeText;
using html::SrcsetCandidate;

const QLatin1String kPlaceholderScheme{"tide-image"};

enum class MediaKind { Video, Audio, Pdf, Image, Other };

QString cardLabel(MediaKind kind) {
    switch (kind) {
        case MediaKind::Video:
            return QStringLiteral("▶ Play Video in Browser");
        case MediaKind::Audio:
            return QStringLiteral("▶ Play Audio in Browser");
        case MediaKind::Pdf:
            return QStringLiteral("Open PDF in Browser");
        case MediaKind::Image:
        case MediaKind::Other:
            break;
    }
    return QStringLiteral("Open Attachment in Browser");
}

bool hasAnySuffix(const QUrl& url, std::initializer_list<const char*> suffixes) {
    const QString path = url.path().toLower();
    for (const char* suffix : suffixes) {
        if (path.endsWith(QLatin1String(suffix))) {
            return true;
        }
    }
    return false;
}

// Feeds often omit the type or send a generic one, so the file name is the fallback.
MediaKind enclosureKind(const QString& rawMime, const QUrl& url) {
    const QString mime = rawMime.trimmed().toLower();
    if (mime.startsWith(QLatin1String("audio/"))) {
        return MediaKind::Audio;
    }
    if (mime.startsWith(QLatin1String("video/"))) {
        return MediaKind::Video;
    }
    if (mime.startsWith(QLatin1String("image/"))) {
        return MediaKind::Image;
    }
    if (mime.startsWith(QLatin1String("application/pdf")) || hasAnySuffix(url, {".pdf"})) {
        return MediaKind::Pdf;
    }
    if (hasAnySuffix(url, {".mp3", ".m4a", ".ogg", ".oga", ".opus", ".wav", ".flac", ".aac"})) {
        return MediaKind::Audio;
    }
    if (hasAnySuffix(url, {".mp4", ".m4v", ".mov", ".webm", ".mkv"})) {
        return MediaKind::Video;
    }
    if (hasAnySuffix(url, {".jpg", ".jpeg", ".png", ".gif", ".webp"})) {
        return MediaKind::Image;
    }
    return MediaKind::Other;
}

// Qt ships no decoder for these.
bool isUnsupportedImage(const QString& type, const QUrl& url) {
    const QString mime = type.trimmed().toLower();
    if (mime.startsWith(QLatin1String("image/"))) {
        return mime.startsWith(QLatin1String("image/avif")) ||
               mime.startsWith(QLatin1String("image/jxl"));
    }
    return hasAnySuffix(url, {".avif", ".jxl"});
}

QString placeholderLink(const QUrl& image) {
    return kPlaceholderScheme + QLatin1String(":load?url=") +
           QString::fromLatin1(QUrl::toPercentEncoding(encodedUrl(image)));
}

class ReaderWalker final : public html::AllowlistWalker {
public:
    ReaderWalker(const QUrl& base, const ReaderHtmlOptions& options)
        : AllowlistWalker(base), options_(options) {}

    void writeEnclosures() {
        for (const Enclosure& enclosure : options_.enclosures) {
            const QUrl url = html::resolveWebUrl(enclosure.url, base());
            const MediaKind kind = enclosureKind(enclosure.mime, url);
            if (url.isEmpty() || kind == MediaKind::Image || shownMedia_.contains(url)) {
                continue;
            }
            const QString title = enclosure.title.trimmed();
            writeCard(kind, url, QUrl(), title.isEmpty() ? url.fileName() : title);
        }
    }

protected:
    bool replace(lxb_dom_node_t* element) override {
        switch (element->local_name) {
            case LXB_TAG_PICTURE:
                replacePicture(element);
                return true;
            case LXB_TAG_IMG:
                replaceImage(element);
                return true;
            case LXB_TAG_VIDEO:
                replaceMedia(element, MediaKind::Video);
                return true;
            case LXB_TAG_AUDIO:
                replaceMedia(element, MediaKind::Audio);
                return true;
            default:
                return false;
        }
    }

private:
    bool mayLoad(const QUrl& image) const {
        return options_.loadRemoteImages || options_.allowedImages.contains(image);
    }

    void writeImage(const html::ImageAttributes& image, const QUrl& url) {
        if (url.isEmpty()) {
            writer().writeText(image.alt);
            return;
        }
        if (!mayLoad(url)) {
            const QString alt = image.alt.simplified();
            const QString label = alt.isEmpty()
                                      ? QStringLiteral("[Image — Click to load]")
                                      : QStringLiteral("[Image: %1 — Click to load]").arg(alt);
            // Raw because the image may sit inside a link, where the writer refuses another <a>.
            writer().writeRaw(
                QLatin1String("<a") +
                attributeText(QLatin1String("class"), reader_class::kImagePlaceholder) +
                attributeText(QLatin1String("href"), placeholderLink(url)) + u'>' +
                escapeText(label) + QLatin1String("</a>"));
            return;
        }
        QString attributes = attributeText(QLatin1String("src"), encodedUrl(url)) +
                             attributeText(QLatin1String("alt"), image.alt);
        if (!image.title.isEmpty()) {
            attributes += attributeText(QLatin1String("title"), image.title);
        }
        if (image.width > 0) {
            attributes += attributeText(QLatin1String("width"), QString::number(image.width));
        }
        if (image.height > 0) {
            attributes += attributeText(QLatin1String("height"), QString::number(image.height));
        }
        writer().writeVoid(LXB_TAG_IMG, attributes);
    }

    void replaceImage(lxb_dom_node_t* element) {
        const html::ImageAttributes image = html::readImage(element, base());
        if (image.trackingPixel) {
            return;
        }
        QUrl url = image.source;
        if (url.isEmpty()) {
            const auto candidates = html::parseSrcset(html::attribute(element, "srcset"), base());
            if (const auto best = html::bestCandidate(candidates)) {
                url = candidates.at(*best).url;
            }
        }
        writeImage(image, url);
    }

    void replacePicture(lxb_dom_node_t* picture) {
        html::ImageAttributes image;
        QVector<SrcsetCandidate> supported;
        QVector<SrcsetCandidate> unsupported;
        const auto collect = [&](lxb_dom_node_t* element) {
            const QString type = html::attribute(element, "type");
            for (const SrcsetCandidate& candidate :
                 html::parseSrcset(html::attribute(element, "srcset"), base())) {
                (isUnsupportedImage(type, candidate.url) ? unsupported : supported)
                    .append(candidate);
            }
        };
        bool haveImage = false;
        for (lxb_dom_node_t* node = html::nextNode(picture, picture); node != nullptr;
             node = html::nextNode(node, picture)) {
            if (html::isHtmlTag(node, LXB_TAG_SOURCE)) {
                collect(node);
            } else if (!haveImage && html::isHtmlTag(node, LXB_TAG_IMG)) {
                haveImage = true;
                image = html::readImage(node, base());
                collect(node);
            }
        }
        if (image.trackingPixel) {
            return;
        }

        QUrl url;
        if (const auto best = html::bestCandidate(supported)) {
            url = supported.at(*best).url;
        } else if (!image.source.isEmpty()) {
            url = image.source;
        } else if (const auto last = html::bestCandidate(unsupported)) {
            url = unsupported.at(*last).url;
        }
        writeImage(image, url);
    }

    void replaceMedia(lxb_dom_node_t* media, MediaKind kind) {
        QUrl url = html::resolveWebUrl(html::attribute(media, "src"), base());
        for (lxb_dom_node_t* node = html::nextNode(media, media); url.isEmpty() && node != nullptr;
             node = html::nextNode(node, media)) {
            if (html::isHtmlTag(node, LXB_TAG_SOURCE)) {
                url = html::resolveWebUrl(html::attribute(node, "src"), base());
            }
        }
        if (url.isEmpty()) {
            return;
        }
        writeCard(kind, url, html::resolveWebUrl(html::attribute(media, "poster"), base()),
                  html::attribute(media, "title").simplified());
    }

    void writeCard(MediaKind kind, const QUrl& url, const QUrl& poster, const QString& title) {
        shownMedia_.insert(url);
        QString card = QLatin1String("<div") +
                       attributeText(QLatin1String("class"), reader_class::kMediaCard) + u'>';
        if (!poster.isEmpty() && mayLoad(poster)) {
            card += QLatin1String("<img") +
                    attributeText(QLatin1String("class"), reader_class::kMediaPoster) +
                    attributeText(QLatin1String("src"), encodedUrl(poster)) +
                    attributeText(QLatin1String("alt"), QString()) + u'>';
        }
        card += QLatin1String("<a") + attributeText(QLatin1String("href"), encodedUrl(url)) + u'>' +
                escapeText(cardLabel(kind)) + QLatin1String("</a>");
        if (!title.isEmpty()) {
            card += QLatin1String(" <span") +
                    attributeText(QLatin1String("class"), reader_class::kMediaTitle) + u'>' +
                    escapeText(title) + QLatin1String("</span>");
        }
        card += QLatin1String("</div>");
        writer().writeRaw(card);
    }

    const ReaderHtmlOptions& options_;
    QSet<QUrl> shownMedia_;
};

}  // namespace

QString prepareHtmlForTextBrowser(const QString& sanitizedHtml, const QUrl& baseUrl,
                                  const ReaderHtmlOptions& options) {
    ReaderWalker walker(baseUrl, options);
    const html::Document document(sanitizedHtml, html::ParseMode::Fragment);
    if (lxb_dom_node_t* body = document.body()) {
        walker.walk(body);
    }
    walker.writeEnclosures();
    return walker.writer().takeHtml();
}

std::optional<QUrl> imageFromPlaceholderLink(const QUrl& link) {
    if (link.scheme() != kPlaceholderScheme) {
        return std::nullopt;
    }
    const QString target =
        QUrlQuery(link).queryItemValue(QStringLiteral("url"), QUrl::FullyDecoded);
    const QUrl image = html::resolveWebUrl(target, QUrl());
    return image.isEmpty() ? std::nullopt : std::optional<QUrl>(image);
}

}  // namespace tide::core
