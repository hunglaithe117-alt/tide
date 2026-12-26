#include "core/mime_decoder.h"

#include <QDate>
#include <QDateTime>
#include <QRegularExpression>
#include <QStringDecoder>
#include <QStringList>
#include <QTime>
#include <QTimeZone>

#include <algorithm>
#include <array>
#include <optional>
#include <utility>

namespace tide::core {
namespace {

constexpr int kMaxPartDepth = 16;
constexpr int kMaxParts = 500;
constexpr qsizetype kMaxHeaderBytes = 256 * 1024;
constexpr qsizetype kMaxHeaderTextLength = 4096;
constexpr qsizetype kMaxEncodedWordBytes = 4096;  // RFC 2047 allows 75; many senders exceed it.

using Headers = QList<QPair<QByteArray, QByteArray>>;  // Lower-case name, unfolded value.

// Takes the line at the start of `rest`, without its ending.
QByteArrayView takeLine(QByteArrayView& rest) {
    const qsizetype newline = rest.indexOf('\n');
    QByteArrayView line = newline < 0 ? rest : rest.first(newline);
    rest = newline < 0 ? QByteArrayView() : rest.sliced(newline + 1);
    if (line.endsWith('\r')) line.chop(1);
    return line;
}

// Reads the header block; `rest` is left at the body.
Headers takeHeaders(QByteArrayView& rest) {
    Headers headers;
    qsizetype used = 0;
    while (!rest.isEmpty()) {
        const QByteArrayView line = takeLine(rest);
        if (line.isEmpty()) break;
        used += line.size();
        if (used > kMaxHeaderBytes) continue;
        if (line.front() == ' ' || line.front() == '\t') {
            // Unfolding removes only the line break (RFC 5322 2.2.3).
            if (!headers.isEmpty()) headers.last().second.append(line);
            continue;
        }
        const qsizetype colon = line.indexOf(':');
        if (colon <= 0) continue;
        headers.append({line.first(colon).trimmed().toByteArray().toLower(),
                        line.sliced(colon + 1).toByteArray()});
    }
    return headers;
}

QByteArray headerValue(const Headers& headers, QByteArrayView name) {
    for (const auto& [key, value] : headers) {
        if (key == name) return value.trimmed();
    }
    return {};
}

struct ContentType {
    QByteArray type;  // Lower case, such as "text/html".
    QByteArray charset;
    QByteArray boundary;
    bool flowed = false;
    bool delSp = false;
};

// Splits "value; name=token; other=\"quoted\"" at the semicolons outside quotes.
ContentType parseContentType(QByteArrayView value) {
    ContentType result;
    qsizetype i = 0;
    const auto skipTo = [&value, &i](char stop) {
        while (i < value.size() && value.at(i) != stop) ++i;
    };
    skipTo(';');
    result.type = value.first(i).trimmed().toByteArray().toLower();
    while (i < value.size()) {
        const qsizetype nameStart = ++i;
        while (i < value.size() && value.at(i) != '=' && value.at(i) != ';') ++i;
        if (i >= value.size() || value.at(i) == ';') continue;
        const QByteArray name =
            value.sliced(nameStart, i - nameStart).trimmed().toByteArray().toLower();
        ++i;
        while (i < value.size() && (value.at(i) == ' ' || value.at(i) == '\t')) ++i;
        QByteArray text;
        if (i < value.size() && value.at(i) == '"') {
            for (++i; i < value.size() && value.at(i) != '"'; ++i) {
                if (value.at(i) == '\\' && i + 1 < value.size()) ++i;
                text.append(value.at(i));
            }
            skipTo(';');
        } else {
            const qsizetype start = i;
            skipTo(';');
            text = value.sliced(start, i - start).trimmed().toByteArray();
        }
        if (name == "charset") result.charset = text;
        if (name == "boundary") result.boundary = text;
        if (name == "format") result.flowed = text.toLower() == "flowed";
        if (name == "delsp") result.delSp = text.toLower() == "yes";
    }
    return result;
}

int hexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

// An "=" that starts no valid escape is kept as text.
void appendUnescaped(QByteArrayView line, QByteArray& out) {
    for (qsizetype i = 0; i < line.size(); ++i) {
        if (line.at(i) == '=' && i + 2 < line.size()) {
            const int high = hexValue(line.at(i + 1));
            const int low = hexValue(line.at(i + 2));
            if (high >= 0 && low >= 0) {
                out.append(static_cast<char>(high * 16 + low));
                i += 2;
                continue;
            }
        }
        out.append(line.at(i));
    }
}

QByteArray decodeQuotedPrintable(QByteArrayView body) {
    QByteArray out;
    out.reserve(body.size());
    while (!body.isEmpty()) {
        const bool endsWithBreak = body.contains('\n');
        QByteArrayView line = takeLine(body);
        // Trailing blanks were added in transit (RFC 2045 6.7).
        while (!line.isEmpty() && (line.back() == ' ' || line.back() == '\t')) line.chop(1);
        const bool soft = line.endsWith('=');
        if (soft) line.chop(1);
        appendUnescaped(line, out);
        if (!soft && endsWithBreak) out.append('\n');
    }
    return out;
}

QByteArray decodeTransfer(QByteArrayView body, const QByteArray& encoding) {
    if (encoding == "base64") return QByteArray::fromBase64(body.toByteArray());
    if (encoding == "quoted-printable") return decodeQuotedPrintable(body);
    return body.toByteArray();
}

// Windows-1252, which is also what mail labelled ISO-8859-1 or US-ASCII really contains.
QString decodeWindows1252(QByteArrayView bytes) {
    static constexpr std::array<char16_t, 32> kHigh{
        0x20AC, 0x81,   0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
        0x2039, 0x0152, 0x8D,   0x017D, 0x8F,   0x90,   0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
        0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D,   0x017E, 0x0178};
    QString text = QString::fromLatin1(bytes);
    for (QChar& c : text) {
        if (c.unicode() >= 0x80 && c.unicode() < 0xA0) c = QChar(kHigh[c.unicode() - 0x80U]);
    }
    return text;
}

QString decodeUtf8OrLegacy(QByteArrayView bytes) {
    return bytes.isValidUtf8() ? QString::fromUtf8(bytes) : decodeWindows1252(bytes);
}

QString decodeCharset(QByteArrayView bytes, const QByteArray& charset) {
    const QByteArray name = charset.trimmed().toLower();
    // Mislabelled UTF-8 is common, and other text almost never happens to be valid UTF-8.
    if (name.isEmpty() || name == "utf-8" || name == "utf8" || name == "us-ascii" ||
        name == "ascii" || name == "iso-8859-1" || name == "latin1" || name == "windows-1252") {
        return decodeUtf8OrLegacy(bytes);
    }
    QStringDecoder decoder(name.constData(), QStringConverter::Flag::Stateless);
    if (!decoder.isValid()) return decodeUtf8OrLegacy(bytes);
    return decoder.decode(bytes);
}

// The charset an HTML part declares about itself, for parts whose header names none.
QByteArray htmlMetaCharset(QByteArrayView html) {
    static const QRegularExpression pattern(
        QStringLiteral(R"(<meta[^>]+charset\s*=\s*["']?\s*([a-z0-9_:.-]+))"),
        QRegularExpression::CaseInsensitiveOption);
    const QString head = QString::fromLatin1(html.first(std::min<qsizetype>(html.size(), 2048)));
    return pattern.match(head).captured(1).toLatin1();
}

// Joins the lines that format=flowed (RFC 3676) broke for display.
QString unflow(const QString& text, bool delSp) {
    QString out;
    bool joined = false;
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (qsizetype i = 0; i < lines.size(); ++i) {
        QString line = lines.at(i);
        if (!line.startsWith(QLatin1Char('>')) && line.startsWith(QLatin1Char(' '))) {
            line.remove(0, 1);  // Space-stuffing.
        }
        if (i > 0 && !joined) out.append(QLatin1Char('\n'));
        joined = line.endsWith(QLatin1Char(' ')) && line != QLatin1String("-- ");
        if (joined && delSp) line.chop(1);
        out.append(line);
    }
    return out;
}

QString plainTextToHtml(const QString& text) {
    QString out;
    QStringList paragraph;
    const auto flush = [&out, &paragraph] {
        if (paragraph.isEmpty()) return;
        out +=
            QStringLiteral("<p>") + paragraph.join(QStringLiteral("<br>")) + QStringLiteral("</p>");
        paragraph.clear();
    };
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (const QString& line : lines) {
        if (line.trimmed().isEmpty()) {
            flush();
        } else {
            paragraph.append(line.toHtmlEscaped());
        }
    }
    flush();
    return out;
}

struct Body {
    std::optional<QString> html;
    std::optional<QString> text;
};

class BodyReader {
public:
    Body read(QByteArrayView part, int depth) {
        const Headers headers = takeHeaders(part);
        return read(headers, part, depth);
    }

    Body read(const Headers& headers, QByteArrayView body, int depth) {
        if (depth > kMaxPartDepth || ++parts_ > kMaxParts) return {};
        ContentType type = parseContentType(headerValue(headers, "content-type"));
        if (type.type.isEmpty()) type.type = "text/plain";
        if (type.type.startsWith("multipart/")) return readMultipart(type, body, depth);

        const bool isHtml = type.type == "text/html";
        if (!isHtml && type.type != "text/plain") return {};
        const QByteArray disposition = headerValue(headers, "content-disposition").toLower();
        if (disposition.startsWith("attachment")) return {};

        const QByteArray encoding = headerValue(headers, "content-transfer-encoding").toLower();
        const QByteArray bytes = decodeTransfer(body, encoding);
        if (isHtml && type.charset.isEmpty()) type.charset = htmlMetaCharset(bytes);
        QString text = decodeCharset(bytes, type.charset);
        text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
        text.remove(QChar::Null);
        // An empty HTML part must not hide a text part that has something to say.
        if (text.trimmed().isEmpty()) return {};

        Body result;
        if (isHtml) {
            result.html = text;
        } else {
            result.text = type.flowed ? unflow(text, type.delSp) : text;
        }
        return result;
    }

private:
    Body readMultipart(const ContentType& type, QByteArrayView body, int depth) {
        if (type.boundary.isEmpty()) return {};
        const QByteArray delimiter = "--" + type.boundary;
        const bool alternative = type.type == "multipart/alternative";

        Body result;
        const auto add = [&](QByteArrayView part) {
            Body child = read(part, depth + 1);
            // Alternatives are ordered from plainest to richest. Elsewhere the first part is the
            // message and later ones are footers or attachments.
            if (child.html && (alternative || !result.html)) result.html = std::move(child.html);
            if (child.text && !result.text) result.text = std::move(child.text);
        };

        const char* const base = body.data();
        QByteArrayView rest = body;
        qsizetype partStart = -1;
        while (!rest.isEmpty()) {
            const qsizetype lineStart = rest.data() - base;
            const QByteArrayView line = takeLine(rest);
            if (!line.startsWith(delimiter)) continue;
            const QByteArrayView tail = line.sliced(delimiter.size()).trimmed();
            const bool closes = tail == "--";
            // A longer boundary that merely starts with this one belongs to a nested part.
            if (!closes && !tail.isEmpty()) continue;
            if (partStart >= 0) add(body.sliced(partStart, lineStart - partStart));
            if (closes) return result;
            partStart = rest.isEmpty() ? body.size() : rest.data() - base;
        }
        // Truncated mail: use the part that never ended.
        if (partStart >= 0) add(body.sliced(partStart));
        return result;
    }

    int parts_ = 0;
};

struct EncodedWord {
    QByteArray charset;
    QByteArray bytes;
    qsizetype end = 0;  // Just past the closing "?=".
};

// Parses "=?charset?B?data?=" at `start`.
std::optional<EncodedWord> encodedWordAt(QByteArrayView text, qsizetype start) {
    const qsizetype charsetEnd = text.indexOf('?', start + 2);
    if (charsetEnd < 0 || charsetEnd + 2 >= text.size() || text.at(charsetEnd + 2) != '?') {
        return std::nullopt;
    }
    const qsizetype dataStart = charsetEnd + 3;
    // Bounded, or a header full of unfinished words would be scanned to its end for each of them.
    const qsizetype length = text.sliced(dataStart)
                                 .first(std::min(text.size() - dataStart, kMaxEncodedWordBytes))
                                 .indexOf("?=");
    if (length < 0) return std::nullopt;
    const qsizetype dataEnd = dataStart + length;

    EncodedWord word;
    word.charset = text.sliced(start + 2, charsetEnd - start - 2).toByteArray();
    const qsizetype language = word.charset.indexOf('*');  // RFC 2231.
    if (language >= 0) word.charset.truncate(language);
    if (word.charset.isEmpty() || word.charset.contains(' ')) return std::nullopt;

    const QByteArray data = text.sliced(dataStart, dataEnd - dataStart).toByteArray();
    const char encoding = text.at(charsetEnd + 1);
    if (encoding == 'B' || encoding == 'b') {
        word.bytes = QByteArray::fromBase64(data);
    } else if (encoding == 'Q' || encoding == 'q') {
        appendUnescaped(QByteArray(data).replace('_', ' '), word.bytes);
    } else {
        return std::nullopt;
    }
    word.end = dataEnd + 2;
    return word;
}

bool isBlank(QByteArrayView text) {
    return std::all_of(text.begin(), text.end(), [](char c) { return c == ' ' || c == '\t'; });
}

struct Address {
    QByteArray name;
    QByteArray address;
};

// The first mailbox of an address list. Works on the raw header: an encoded word may contain
// commas or brackets that mean nothing.
Address firstAddress(QByteArrayView value) {
    QByteArray text;
    QByteArray comment;
    QByteArray address;
    bool inQuotes = false;
    bool inAngle = false;
    int commentDepth = 0;
    for (qsizetype i = 0; i < value.size(); ++i) {
        char c = value.at(i);
        const bool escaped = c == '\\' && (inQuotes || commentDepth > 0) && i + 1 < value.size();
        if (escaped) c = value.at(++i);
        if (commentDepth > 0) {
            if (!escaped && c == '(') ++commentDepth;
            if (!escaped && c == ')' && --commentDepth == 0) continue;
            comment.append(c);
        } else if (inQuotes) {
            if (!escaped && c == '"') {
                inQuotes = false;
            } else {
                text.append(c);
            }
        } else if (inAngle) {
            if (c == '>') break;
            address.append(c);
        } else if (c == '"') {
            inQuotes = true;
        } else if (c == '(') {
            ++commentDepth;
        } else if (c == '<') {
            inAngle = true;
        } else if (c == ',') {
            if (!text.trimmed().isEmpty()) break;
        } else {
            text.append(c);
        }
    }
    if (inAngle) return {text.trimmed(), address.trimmed()};
    if (text.contains('@')) return {comment.trimmed(), text.trimmed()};
    return {text.trimmed(), {}};
}

// Seconds east of UTC, or unset for a zone this cannot name.
std::optional<int> zoneOffset(const QString& zone) {
    if (zone.isEmpty()) return 0;
    if (zone.startsWith(QLatin1Char('+')) || zone.startsWith(QLatin1Char('-'))) {
        const int hours = zone.mid(1, 2).toInt();
        const int minutes = zone.mid(3, 2).toInt();
        if (hours > 23 || minutes > 59) return std::nullopt;
        const int seconds = (hours * 60 + minutes) * 60;
        return zone.startsWith(QLatin1Char('-')) ? -seconds : seconds;
    }
    static constexpr std::array kZones{
        std::pair{"EDT", -4}, std::pair{"EST", -5}, std::pair{"CDT", -5}, std::pair{"CST", -6},
        std::pair{"MDT", -6}, std::pair{"MST", -7}, std::pair{"PDT", -7}, std::pair{"PST", -8}};
    for (const auto& [name, hours] : kZones) {
        if (zone.compare(QLatin1String(name), Qt::CaseInsensitive) == 0) return hours * 3600;
    }
    return 0;  // GMT, UT, Z, and unknown names, which RFC 5322 says to read as UTC.
}

std::optional<qint64> parseDate(const QByteArray& value) {
    static const QRegularExpression pattern(
        QStringLiteral(R"(^\s*(?:[a-z]+\s*,?\s*)?(\d{1,2})[\s-]+([a-z]{3})[a-z]*[\s-]+(\d{2,4})\s+)"
                       R"((\d{1,2}):(\d{2})(?::(\d{2}))?(?:\.\d+)?\s*([+-]\d{4}|[a-z]+)?)"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch match = pattern.match(QString::fromLatin1(value));
    if (!match.hasMatch()) return std::nullopt;

    static const QString months = QStringLiteral("janfebmaraprmayjunjulaugsepoctnovdec");
    const qsizetype month = months.indexOf(match.captured(2).toLower());
    if (month < 0 || month % 3 != 0) return std::nullopt;
    int year = match.captured(3).toInt();
    if (match.capturedLength(3) == 2) year += year < 50 ? 2000 : 1900;
    if (match.capturedLength(3) == 3) year += 1900;

    const QDate date(year, static_cast<int>(month / 3) + 1, match.captured(1).toInt());
    // A leap second has no QTime.
    const QTime time(match.captured(4).toInt(), match.captured(5).toInt(),
                     std::min(match.captured(6).toInt(), 59));
    const std::optional<int> offset = zoneOffset(match.captured(7));
    if (!date.isValid() || !time.isValid() || !offset) return std::nullopt;
    const qint64 seconds = QDateTime(date, time, QTimeZone::utc()).toSecsSinceEpoch() - *offset;
    return seconds > 0 ? std::optional<qint64>(seconds) : std::nullopt;
}

QString messageIdFrom(const QByteArray& value) {
    const qsizetype open = value.indexOf('<');
    const qsizetype close = value.indexOf('>', open + 1);
    const QByteArray id = open >= 0 && close > open ? value.mid(open + 1, close - open - 1) : value;
    return QString::fromLatin1(id).simplified();
}

}  // namespace

QString MimeDecoder::decodeHeaderText(QByteArrayView value) {
    QString out;
    // Bytes of a run of encoded words in one charset: some senders split a character between two.
    QByteArray pending;
    QByteArray pendingCharset;
    const auto flush = [&] {
        if (!pending.isEmpty()) out += decodeCharset(pending, pendingCharset);
        pending.clear();
    };

    qsizetype plainStart = 0;
    qsizetype searchFrom = 0;
    bool afterWord = false;
    while (true) {
        const qsizetype start = value.indexOf("=?", searchFrom);
        if (start < 0) break;
        std::optional<EncodedWord> word = encodedWordAt(value, start);
        if (!word) {
            searchFrom = start + 2;
            continue;
        }
        const QByteArrayView between = value.sliced(plainStart, start - plainStart);
        // Blanks between two encoded words only separate them.
        if (!(afterWord && isBlank(between))) {
            flush();
            out += decodeUtf8OrLegacy(between);
        }
        if (pendingCharset.compare(word->charset, Qt::CaseInsensitive) != 0) flush();
        pendingCharset = word->charset;
        pending += word->bytes;
        afterWord = true;
        plainStart = searchFrom = word->end;
    }
    flush();
    out += decodeUtf8OrLegacy(value.sliced(plainStart));

    // An encoded word can smuggle line breaks and other controls into a title.
    for (QChar& c : out) {
        if (c.category() == QChar::Other_Control) c = QLatin1Char(' ');
    }
    return out.simplified().left(kMaxHeaderTextLength);
}

MimeMessage MimeDecoder::decode(const QByteArray& raw) {
    QByteArrayView rest(raw);
    const Headers headers = takeHeaders(rest);

    MimeMessage message;
    message.subject = decodeHeaderText(headerValue(headers, "subject"));
    const Address from = firstAddress(headerValue(headers, "from"));
    message.fromName = decodeHeaderText(from.name);
    message.fromAddress = decodeHeaderText(from.address);
    message.messageId = messageIdFrom(headerValue(headers, "message-id"));
    if (const std::optional<qint64> date = parseDate(headerValue(headers, "date"))) {
        message.date = *date;
        message.hasDate = true;
    }

    const Body body = BodyReader().read(headers, rest, 1);
    if (body.html) {
        message.html = *body.html;
    } else if (body.text) {
        message.html = plainTextToHtml(*body.text);
        message.htmlFromPlainText = true;
    }
    return message;
}

}  // namespace tide::core
