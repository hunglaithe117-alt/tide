// Decodes an RFC 5322 e-mail with MIME parts into the few fields a newsletter article needs.
//
// Pure and tolerant: broken structure, encodings and charsets degrade to the best readable text,
// never to an error. The input is attacker-controlled, so nesting and part counts are bounded.
#pragma once

#include <QByteArray>
#include <QByteArrayView>
#include <QString>

namespace tide::core {

struct MimeMessage {
    QString subject;
    QString fromName;     // Display name; empty when the header has only an address.
    QString fromAddress;  // Of the first author.
    QString messageId;    // Without the angle brackets; empty when missing.
    qint64 date = 0;      // UTC epoch seconds, meaningful only when hasDate.
    bool hasDate = false;

    // The body. HTML exactly as sent, NOT sanitized; or, when the message has no HTML, its plain
    // text escaped into paragraphs. Attachments are ignored.
    QString html;
    bool htmlFromPlainText = false;
};

class MimeDecoder {
public:
    MimeDecoder() = delete;

    static MimeMessage decode(const QByteArray& raw);

    // An unfolded header value with its RFC 2047 encoded words resolved.
    static QString decodeHeaderText(QByteArrayView value);
};

}  // namespace tide::core
