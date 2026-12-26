// Builds an outgoing RFC 5322 e-mail with a plain text and an HTML version of the same content.
//
// Subjects and names come from feeds, so they are hostile: nothing in them can start a new header
// or a new body part.
#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include <optional>

namespace tide::net {

struct MailContent {
    QString fromName;
    QString from;  // Address only.
    QStringList to;
    QString subject;
    QString text;
    QString html;
    qint64 date = 0;  // Epoch seconds.
    // Identifies the message. A repeated delivery with the same id shows up once in most clients.
    QString messageIdLocalPart;
};

// The address in the form an SMTP envelope takes, with an international domain in its ASCII form.
// Nullopt unless it is a plain `local@domain`: no display name, quoting, spaces or control
// characters.
std::optional<QByteArray> envelopeAddress(const QString& address);

// Nullopt when an address is unusable. Lines end in CRLF and stay well under the 998-byte limit.
std::optional<QByteArray> composeMail(const MailContent& content);

// `Name: value` with a non-ASCII value in RFC 2047 encoded words, folded, without the final CRLF.
// Control characters in the value become spaces.
QByteArray encodedHeader(const QByteArray& name, const QString& value);

// "Fri, 25 Dec 2026 08:00:00 +0000", whatever the user's locale. RSS uses the same form.
QString rfc5322Date(qint64 epochSeconds);

// The payload of an SMTP DATA command, final dot included: bare line breaks become CRLF and a
// line that starts with a dot gets a second one, so that content can never end the message early.
QByteArray smtpDataPayload(const QByteArray& message);

}  // namespace tide::net
