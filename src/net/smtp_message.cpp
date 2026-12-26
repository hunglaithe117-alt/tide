#include "net/smtp_message.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QLocale>
#include <QTimeZone>
#include <QUrl>

#include <algorithm>

namespace tide::net {
namespace {

// RFC 2047 allows 75 characters per encoded word. "=?UTF-8?B?" and "?=" take 12 of them, which
// leaves 60 characters of Base64, or 45 bytes.
constexpr qsizetype kEncodedWordBytes = 45;
constexpr qsizetype kFoldColumn = 76;
constexpr qsizetype kMaxLocalPart = 64;
constexpr qsizetype kMaxAddress = 254;

QString withoutControls(const QString& value) {
    QString out = value;
    for (QChar& c : out) {
        if (c.category() == QChar::Other_Control || c == QChar::LineSeparator ||
            c == QChar::ParagraphSeparator) {
            c = QLatin1Char(' ');
        }
    }
    return out.trimmed();
}

bool isPlainHeaderText(const QString& value) {
    // "=?" would be read back as an encoded word.
    if (value.contains(QLatin1String("=?"))) return false;
    qsizetype word = 0;
    for (const QChar c : value) {
        if (c.unicode() < 0x20 || c.unicode() > 0x7e) return false;
        word = c == QLatin1Char(' ') ? 0 : word + 1;
        if (word > kFoldColumn - 2) return false;  // Nowhere to fold.
    }
    return true;
}

// Each word holds a whole number of characters.
QByteArrayList encodedWords(const QString& value) {
    QByteArrayList words;
    QByteArray chunk;
    const auto flush = [&] {
        if (!chunk.isEmpty()) words.append("=?UTF-8?B?" + chunk.toBase64() + "?=");
        chunk.clear();
    };
    const QList<uint> characters = value.toUcs4();
    for (const uint character : characters) {
        const char32_t code = character;
        const QByteArray bytes = QString::fromUcs4(&code, 1).toUtf8();
        if (chunk.size() + bytes.size() > kEncodedWordBytes) flush();
        chunk += bytes;
    }
    flush();
    return words;
}

QByteArray fold(const QByteArray& name, const QByteArrayList& words) {
    QByteArray out = name + ':';
    qsizetype column = out.size();
    bool first = true;
    for (const QByteArray& word : words) {
        if (!first && column + 1 + word.size() > kFoldColumn) {
            out += "\r\n";
            column = 0;
        }
        out += ' ' + word;
        column += 1 + word.size();
        first = false;
    }
    return out;
}

QByteArray base64Body(const QString& text) {
    const QByteArray encoded = text.toUtf8().toBase64();
    QByteArray out;
    out.reserve(encoded.size() + encoded.size() / 38 + 2);
    for (qsizetype i = 0; i < encoded.size(); i += 76) out += encoded.mid(i, 76) + "\r\n";
    return out;
}

QByteArray part(const QByteArray& type, const QString& body) {
    return "Content-Type: " + type +
           "; charset=utf-8\r\nContent-Transfer-Encoding: base64\r\n\r\n" + base64Body(body);
}

QByteArray domainOf(const QByteArray& address) { return address.mid(address.indexOf('@') + 1); }

}  // namespace

std::optional<QByteArray> envelopeAddress(const QString& address) {
    const QString trimmed = address.trimmed();
    const qsizetype at = trimmed.lastIndexOf(QLatin1Char('@'));
    if (at <= 0 || at > kMaxLocalPart) return std::nullopt;

    const QString local = trimmed.left(at);
    static const QString kAtomSymbols = QStringLiteral("!#$%&'*+-/=?^_`{|}~.");
    for (const QChar c : local) {
        const bool alphanumeric = c.unicode() < 0x80 && c.isLetterOrNumber();
        if (!alphanumeric && !kAtomSymbols.contains(c)) return std::nullopt;
    }
    if (local.startsWith(QLatin1Char('.')) || local.endsWith(QLatin1Char('.')) ||
        local.contains(QLatin1String(".."))) {
        return std::nullopt;
    }

    const QByteArray domain = QUrl::toAce(trimmed.mid(at + 1));
    const bool validDomain =
        !domain.isEmpty() && !domain.startsWith('.') && !domain.endsWith('.') &&
        !domain.contains("..") && std::all_of(domain.cbegin(), domain.cend(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                   c == '-' || c == '.';
        });
    if (!validDomain) return std::nullopt;

    const QByteArray result = local.toLatin1() + '@' + domain;
    if (result.size() > kMaxAddress) return std::nullopt;
    return result;
}

QByteArray encodedHeader(const QByteArray& name, const QString& value) {
    const QString clean = withoutControls(value);
    return fold(name, isPlainHeaderText(clean) ? clean.toLatin1().simplified().split(' ')
                                               : encodedWords(clean));
}

QString rfc5322Date(qint64 epochSeconds) {
    return QLocale::c().toString(QDateTime::fromSecsSinceEpoch(epochSeconds, QTimeZone::utc()),
                                 QStringLiteral("ddd, dd MMM yyyy HH:mm:ss")) +
           QStringLiteral(" +0000");
}

std::optional<QByteArray> composeMail(const MailContent& content) {
    const std::optional<QByteArray> from = envelopeAddress(content.from);
    if (!from || content.to.isEmpty()) return std::nullopt;
    QByteArrayList recipients;
    for (const QString& address : content.to) {
        const std::optional<QByteArray> recipient = envelopeAddress(address);
        if (!recipient) return std::nullopt;
        recipients.append('<' + *recipient + '>');
    }
    for (qsizetype i = 0; i + 1 < recipients.size(); ++i) recipients[i] += ',';

    QByteArrayList sender;
    // Always encoded: a name may hold commas, quotes or angle brackets.
    const QString name = withoutControls(content.fromName);
    if (!name.isEmpty()) sender = encodedWords(name);
    sender.append('<' + *from + '>');

    // The Base64 parts cannot hold a line starting with "--", so no content can forge a boundary.
    const QByteArray seed = (content.subject + content.text + content.html).toUtf8();
    const QByteArray boundary =
        "tide-" + QCryptographicHash::hash(seed, QCryptographicHash::Sha256).toHex().left(32);

    // The id may only hold characters that need no quoting.
    QByteArray id;
    for (const QChar c : content.messageIdLocalPart) {
        if (c.unicode() < 0x80 && (c.isLetterOrNumber() || c == QLatin1Char('-'))) {
            id += c.toLatin1();
        }
    }
    if (id.isEmpty()) id = boundary;

    QByteArray out;
    out += fold("From", sender) + "\r\n";
    out += fold("To", recipients) + "\r\n";
    out += encodedHeader("Subject", content.subject) + "\r\n";
    out += "Date: " + rfc5322Date(content.date).toLatin1() + "\r\n";
    out += "Message-ID: <" + id + '@' + domainOf(*from) + ">\r\n";
    out += "MIME-Version: 1.0\r\n";
    // Keeps vacation responders quiet.
    out += "Auto-Submitted: auto-generated\r\n";
    out += "Content-Type: multipart/alternative;\r\n boundary=\"" + boundary + "\"\r\n\r\n";
    out += "--" + boundary + "\r\n" + part("text/plain", content.text);
    out += "--" + boundary + "\r\n" + part("text/html", content.html);
    out += "--" + boundary + "--\r\n";
    return out;
}

QByteArray smtpDataPayload(const QByteArray& message) {
    QByteArray out;
    out.reserve(message.size() + message.size() / 32 + 5);
    bool lineStart = true;
    for (qsizetype i = 0; i < message.size(); ++i) {
        const char c = message.at(i);
        if (c == '\r' || c == '\n') {
            if (c == '\r' && i + 1 < message.size() && message.at(i + 1) == '\n') ++i;
            out += "\r\n";
            lineStart = true;
            continue;
        }
        if (lineStart && c == '.') out += '.';
        out += c;
        lineStart = false;
    }
    if (!lineStart) out += "\r\n";
    return out + ".\r\n";
}

}  // namespace tide::net
