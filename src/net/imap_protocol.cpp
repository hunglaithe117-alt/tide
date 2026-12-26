#include "net/imap_protocol.h"

#include <QStringEncoder>

#include <algorithm>
#include <utility>

namespace tide::net {
namespace {

constexpr int kMaxListDepth = 32;

struct Value {
    enum class Kind { Nil, Atom, String, List };

    Kind kind = Kind::Nil;
    QByteArray bytes;
    std::vector<Value> items;
};

bool isDigits(QByteArrayView text) {
    return !text.isEmpty() &&
           std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; });
}

// Decimal digits only: QByteArray::toUInt would also take signs and surrounding spaces.
std::optional<quint32> parseNumber(QByteArrayView text) {
    if (!isDigits(text)) return std::nullopt;
    bool ok = false;
    const quint32 value = text.toUInt(&ok);
    return ok ? std::optional<quint32>(value) : std::nullopt;
}

ImapResponse::Status statusFrom(const QByteArray& word) {
    if (word == "OK") return ImapResponse::Status::Ok;
    if (word == "NO") return ImapResponse::Status::No;
    if (word == "BAD") return ImapResponse::Status::Bad;
    if (word == "BYE") return ImapResponse::Status::Bye;
    if (word == "PREAUTH") return ImapResponse::Status::PreAuth;
    return ImapResponse::Status::None;
}

QByteArrayView firstWord(QByteArrayView text) {
    const qsizetype space = text.indexOf(' ');
    return space < 0 ? text : text.first(space);
}

QByteArrayView afterFirstWord(QByteArrayView text) {
    const qsizetype space = text.indexOf(' ');
    return space < 0 ? QByteArrayView() : text.sliced(space + 1);
}

// Status text is for people and may legally end in "{12}", which must not start a literal.
bool isStatusLine(QByteArrayView text) {
    if (text.startsWith('+')) return true;
    return statusFrom(firstWord(afterFirstWord(text)).toByteArray().toUpper()) !=
           ImapResponse::Status::None;
}

void parseStatusText(QByteArrayView text, ImapResponse* out) {
    if (!text.startsWith('[')) return;
    const qsizetype end = text.indexOf(']');
    if (end < 0) return;
    const QByteArrayView inside = text.sliced(1, end - 1);
    out->code = firstWord(inside).toByteArray().toUpper();
    out->codeArguments = afterFirstWord(inside).toByteArray();
}

template <typename Literals>
class ValueReader {
public:
    ValueReader(QByteArrayView text, qsizetype position, Literals& literals)
        : text_(text), position_(position), literals_(literals) {}

    bool read(Value* out, int depth = 0) {
        skipSpaces();
        if (atLiteral()) {
            out->kind = Value::Kind::String;
            out->bytes = std::move(literals_[nextLiteral_++].data);
            return true;
        }
        if (position_ >= text_.size()) return false;
        const char c = text_.at(position_);
        if (c == '(') return readList(out, depth);
        if (c == '"') return readQuoted(out);
        return readAtom(out);
    }

private:
    bool atLiteral() const {
        return nextLiteral_ < literals_.size() && literals_[nextLiteral_].position == position_;
    }

    // Stops at a literal: the text on both sides of one is joined, so spaces can follow directly.
    void skipSpaces() {
        while (!atLiteral() && position_ < text_.size() && text_.at(position_) == ' ') ++position_;
    }

    bool readList(Value* out, int depth) {
        if (depth >= kMaxListDepth) return false;
        out->kind = Value::Kind::List;
        ++position_;
        while (true) {
            skipSpaces();
            if (!atLiteral() && position_ < text_.size() && text_.at(position_) == ')') {
                ++position_;
                return true;
            }
            Value item;
            if (!read(&item, depth + 1)) return false;
            out->items.push_back(std::move(item));
        }
    }

    bool readQuoted(Value* out) {
        out->kind = Value::Kind::String;
        for (++position_; position_ < text_.size(); ++position_) {
            char c = text_.at(position_);
            if (c == '"') {
                ++position_;
                return true;
            }
            if (c == '\\') {
                if (++position_ >= text_.size()) return false;
                c = text_.at(position_);
            }
            out->bytes.append(c);
        }
        return false;
    }

    bool readAtom(Value* out) {
        const qsizetype start = position_;
        bool inBrackets = false;  // BODY[HEADER.FIELDS (DATE)] is one atom.
        for (; position_ < text_.size(); ++position_) {
            const char c = text_.at(position_);
            if (c == '[') inBrackets = true;
            if (c == ']') inBrackets = false;
            if (!inBrackets && (c == ' ' || c == '(' || c == ')' || c == '"')) break;
        }
        if (position_ == start) return false;
        out->bytes = text_.sliced(start, position_ - start).toByteArray();
        out->kind = out->bytes.compare("NIL", Qt::CaseInsensitive) == 0 ? Value::Kind::Nil
                                                                        : Value::Kind::Atom;
        return true;
    }

    QByteArrayView text_;
    qsizetype position_;
    Literals& literals_;
    std::size_t nextLiteral_ = 0;
};

bool readFetchItems(Value& list, ImapFetchItem* out) {
    if (list.kind != Value::Kind::List || list.items.size() % 2 != 0) return false;
    for (std::size_t i = 0; i < list.items.size(); i += 2) {
        if (list.items[i].kind != Value::Kind::Atom) return false;
        const QByteArray name = list.items[i].bytes.toUpper();
        Value& value = list.items[i + 1];
        if (name == "UID") {
            out->uid = parseNumber(value.bytes);
            if (!out->uid || *out->uid == 0) return false;
        } else if (name == "RFC822.SIZE") {
            // RFC 9051 widens this to 63 bits; a larger number is only ever "too large".
            bool ok = false;
            const qint64 size = value.bytes.toLongLong(&ok);
            if (!ok || size < 0) return false;
            out->size = size;
        } else if (name == "BODY[]" && value.kind != Value::Kind::Nil) {
            out->body = std::move(value.bytes);
        }
    }
    return true;
}

// The announced length when `line` ends in "{123}", and where the marker starts.
struct LiteralMarker {
    qsizetype start = -1;
    qint64 length = 0;
};

LiteralMarker literalMarker(QByteArrayView line) {
    if (!line.endsWith('}')) return {};
    const qsizetype start = line.lastIndexOf('{');
    if (start < 0) return {};
    const QByteArrayView digits = line.sliced(start + 1, line.size() - start - 2);
    if (!isDigits(digits)) return {};
    // Longer numbers could overflow; any cap is far below this value.
    constexpr qint64 kHuge = 1'000'000'000'000;
    return {start, digits.size() > 12 ? kHuge : digits.toLongLong()};
}

bool isQuotable(QByteArrayView text) {
    return std::all_of(text.begin(), text.end(), [](char c) { return c >= 0x20 && c < 0x7f; });
}

class CommandBuilder {
public:
    explicit CommandBuilder(const QByteArray& tag) : current_(tag) {}

    CommandBuilder& raw(QByteArrayView text) {
        current_.append(text);
        return *this;
    }

    CommandBuilder& string(const QByteArray& text) {
        if (isQuotable(text)) {
            QByteArray escaped = text;
            escaped.replace('\\', "\\\\").replace('"', "\\\"");
            current_.append('"').append(escaped).append('"');
        } else {
            current_.append('{').append(QByteArray::number(text.size())).append("}\r\n");
            pieces_.append(std::exchange(current_, text));
        }
        return *this;
    }

    ImapCommand build() {
        current_.append("\r\n");
        pieces_.append(current_);
        return ImapCommand{pieces_};
    }

private:
    QByteArray current_;
    QVector<QByteArray> pieces_;
};

}  // namespace

ImapParser::ImapParser(ImapLimits limits) : limits_(limits) {}

bool ImapParser::fail(ImapParseError error) {
    error_ = error;
    text_.clear();
    literals_.clear();
    return false;
}

bool ImapParser::feed(QByteArrayView data) {
    while (error_ == ImapParseError::None && !data.isEmpty()) {
        if (literalRemaining_ > 0) {
            const qsizetype take = std::min(data.size(), qsizetype(literalRemaining_));
            literals_.back().data.append(data.first(take));
            literalRemaining_ -= take;
            data = data.sliced(take);
            continue;
        }
        const qsizetype newline = data.indexOf('\n');
        const qsizetype take = newline < 0 ? data.size() : newline + 1;
        textBytes_ += take;
        if (textBytes_ > limits_.maxTextBytes) return fail(ImapParseError::TextTooLong);
        text_.append(data.first(take));
        data = data.sliced(take);
        if (newline >= 0) onLineEnd();
    }
    return error_ == ImapParseError::None;
}

bool ImapParser::onLineEnd() {
    text_.chop(1);
    if (text_.endsWith('\r')) text_.chop(1);

    // Only what follows the previous literal can announce the next one.
    const qsizetype segment = literals_.empty() ? 0 : literals_.back().position;
    const LiteralMarker marker = literalMarker(QByteArrayView(text_).sliced(segment));
    if (marker.start < 0 || isStatusLine(text_)) return finishResponse();

    literalBytes_ += marker.length;
    if (literalBytes_ > limits_.maxLiteralBytes) return fail(ImapParseError::LiteralTooLarge);
    text_.truncate(segment + marker.start);
    // Not reserved up front: the memory follows the bytes that really arrive.
    literals_.push_back(Literal{text_.size(), {}});
    literalRemaining_ = marker.length;
    return true;
}

bool ImapParser::finishResponse() {
    const QByteArray text = std::exchange(text_, {});
    std::vector<Literal> literals = std::exchange(literals_, {});
    textBytes_ = 0;
    literalBytes_ = 0;

    ImapResponse response;
    if (text.startsWith('+')) {
        response.kind = ImapResponse::Kind::Continuation;
        ready_.push_back(std::move(response));
        return true;
    }

    const QByteArrayView view(text);
    const QByteArrayView tag = firstWord(view);
    const QByteArrayView rest = afterFirstWord(view);
    const QByteArray word = firstWord(rest).toByteArray().toUpper();
    if (tag.isEmpty() || word.isEmpty()) return fail(ImapParseError::Malformed);

    response.status = statusFrom(word);
    if (response.status != ImapResponse::Status::None) {
        parseStatusText(afterFirstWord(rest), &response);
    }
    if (tag != "*") {
        response.kind = ImapResponse::Kind::Tagged;
        response.tag = tag.toByteArray();
        const bool completes = response.status == ImapResponse::Status::Ok ||
                               response.status == ImapResponse::Status::No ||
                               response.status == ImapResponse::Status::Bad;
        if (!completes) return fail(ImapParseError::Malformed);
        ready_.push_back(std::move(response));
        return true;
    }
    if (response.status != ImapResponse::Status::None) {
        ready_.push_back(std::move(response));
        return true;
    }

    QByteArrayView arguments = afterFirstWord(rest);
    if (isDigits(word)) {
        const std::optional<quint32> number = parseNumber(word);
        if (!number) return fail(ImapParseError::Malformed);
        response.number = *number;
        response.name = firstWord(arguments).toByteArray().toUpper();
        arguments = afterFirstWord(arguments);
    } else {
        response.name = word;
    }

    if (response.name == "FETCH") {
        ValueReader reader(view, arguments.isNull() ? view.size() : arguments.data() - view.data(),
                           literals);
        Value list;
        if (!reader.read(&list) || !readFetchItems(list, &response.fetch)) {
            return fail(ImapParseError::Malformed);
        }
    } else if (response.name == "SEARCH") {
        while (!arguments.isEmpty()) {
            const QByteArrayView hit = firstWord(arguments);
            arguments = afterFirstWord(arguments);
            if (hit.isEmpty()) continue;
            const std::optional<quint32> number = parseNumber(hit);
            if (!number || *number == 0) return fail(ImapParseError::Malformed);
            response.searchHits.append(*number);
        }
    } else {
        response.arguments = arguments.toByteArray();
    }
    ready_.push_back(std::move(response));
    return true;
}

std::optional<ImapResponse> ImapParser::next() {
    if (ready_.empty()) return std::nullopt;
    ImapResponse response = std::move(ready_.front());
    ready_.pop_front();
    return response;
}

std::optional<ImapCommand> ImapCommands::login(const QByteArray& tag, const QString& username,
                                               const QString& password) {
    if (username.contains(QChar::Null) || password.contains(QChar::Null)) return std::nullopt;
    return CommandBuilder(tag)
        .raw(" LOGIN ")
        .string(username.toUtf8())
        .raw(" ")
        .string(password.toUtf8())
        .build();
}

ImapCommand ImapCommands::examine(const QByteArray& tag, const QString& mailbox) {
    return CommandBuilder(tag).raw(" EXAMINE ").string(encodeMailboxName(mailbox)).build();
}

ImapCommand ImapCommands::searchUidsFrom(const QByteArray& tag, quint32 firstUid) {
    return CommandBuilder(tag)
        .raw(" UID SEARCH UID ")
        .raw(QByteArray::number(firstUid))
        .raw(":*")
        .build();
}

ImapCommand ImapCommands::searchSequenceFrom(const QByteArray& tag, quint32 firstSequence) {
    return CommandBuilder(tag)
        .raw(" UID SEARCH ")
        .raw(QByteArray::number(firstSequence))
        .raw(":*")
        .build();
}

ImapCommand ImapCommands::fetchSizes(const QByteArray& tag, const QVector<quint32>& uids) {
    QByteArray set;
    for (const quint32 uid : uids) {
        if (!set.isEmpty()) set.append(',');
        set.append(QByteArray::number(uid));
    }
    return CommandBuilder(tag).raw(" UID FETCH ").raw(set).raw(" (RFC822.SIZE)").build();
}

ImapCommand ImapCommands::fetchMessage(const QByteArray& tag, quint32 uid) {
    return CommandBuilder(tag)
        .raw(" UID FETCH ")
        .raw(QByteArray::number(uid))
        .raw(" (ENVELOPE BODY.PEEK[])")
        .build();
}

ImapCommand ImapCommands::logout(const QByteArray& tag) {
    return CommandBuilder(tag).raw(" LOGOUT").build();
}

QByteArray ImapCommands::encodeMailboxName(const QString& name) {
    QByteArray out;
    QString pending;  // A run of characters that need encoding.
    const auto flush = [&out, &pending] {
        if (pending.isEmpty()) return;
        QStringEncoder encoder(QStringConverter::Utf16BE);
        const QByteArray utf16 = encoder.encode(pending);
        QByteArray base64 = utf16.toBase64(QByteArray::OmitTrailingEquals);
        base64.replace('/', ',');
        out.append('&').append(base64).append('-');
        pending.clear();
    };
    for (const QChar c : name) {
        if (c.unicode() >= 0x20 && c.unicode() < 0x7f) {
            flush();
            if (c == QLatin1Char('&')) {
                out.append("&-");
            } else {
                out.append(c.toLatin1());
            }
        } else {
            pending.append(c);
        }
    }
    flush();
    return out;
}

}  // namespace tide::net
