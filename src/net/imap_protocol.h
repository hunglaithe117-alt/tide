// The parts of IMAP4rev1 (RFC 3501) that a read-only newsletter client needs: an incremental
// response parser and command builders. No sockets.
//
// The server is not trusted. Every size it announces is checked before memory is set aside for it.
#pragma once

#include <QByteArray>
#include <QByteArrayView>
#include <QString>
#include <QVector>

#include <deque>
#include <optional>
#include <vector>

namespace tide::net {

struct ImapLimits {
    qint64 maxLiteralBytes = 10LL * 1024 * 1024;
    // One response without its literals. A SEARCH reply lists every hit on one line.
    qint64 maxTextBytes = 1024LL * 1024;
};

enum class ImapParseError {
    None,
    Malformed,
    TextTooLong,
    LiteralTooLarge  // All literals of one response together exceed maxLiteralBytes.
};

struct ImapFetchItem {
    std::optional<quint32> uid;
    std::optional<qint64> size;      // RFC822.SIZE
    std::optional<QByteArray> body;  // BODY[]; unset when absent or NIL.
};

struct ImapResponse {
    enum class Kind { Untagged, Tagged, Continuation };
    enum class Status { None, Ok, No, Bad, Bye, PreAuth };

    Kind kind = Kind::Untagged;
    QByteArray tag;                // Tagged only.
    Status status = Status::None;  // Always set for Tagged.
    // The bracketed code of a status response, "[UIDVALIDITY 42]" => "UIDVALIDITY", "42".
    QByteArray code;
    QByteArray codeArguments;

    // Untagged data. `name` is upper case, such as "SEARCH", "EXISTS" or "FETCH".
    QByteArray name;
    quint32 number = 0;           // The message count or sequence number before the name.
    QByteArray arguments;         // CAPABILITY and other single-line data, unparsed.
    QVector<quint32> searchHits;  // SEARCH
    ImapFetchItem fetch;          // FETCH
};

// Feed bytes in whatever pieces the socket delivers, then take responses until next() is empty.
class ImapParser {
public:
    explicit ImapParser(ImapLimits limits = {});

    // Returns false once the stream has failed. Responses completed before the failure can still
    // be taken; everything after it is discarded.
    bool feed(QByteArrayView data);

    std::optional<ImapResponse> next();

    ImapParseError error() const { return error_; }

private:
    struct Literal {
        qsizetype position;  // Where in text_ it belongs.
        QByteArray data;
    };

    bool onLineEnd();
    bool finishResponse();
    bool fail(ImapParseError error);

    const ImapLimits limits_;
    ImapParseError error_ = ImapParseError::None;
    QByteArray text_;  // The current response with its literals cut out.
    std::vector<Literal> literals_;
    qint64 textBytes_ = 0;         // Includes the literal markers cut from text_.
    qint64 literalBytes_ = 0;      // Announced so far in this response.
    qint64 literalRemaining_ = 0;  // Still to arrive for literals_.back().
    std::deque<ImapResponse> ready_;
};

// A command in the pieces it must be sent in. After each piece but the last, wait for the server's
// continuation response.
struct ImapCommand {
    QVector<QByteArray> pieces;
};

class ImapCommands {
public:
    ImapCommands() = delete;

    // User text becomes a quoted string or a literal, so it can never end the command and start
    // another. Unset when an argument holds a NUL, which IMAP cannot carry.
    static std::optional<ImapCommand> login(const QByteArray& tag, const QString& username,
                                            const QString& password);

    // EXAMINE is the read-only SELECT.
    static ImapCommand examine(const QByteArray& tag, const QString& mailbox);

    static ImapCommand searchUidsFrom(const QByteArray& tag, quint32 firstUid);

    // UIDs of the messages from sequence number `firstSequence` to the end of the mailbox.
    static ImapCommand searchSequenceFrom(const QByteArray& tag, quint32 firstSequence);

    static ImapCommand fetchSizes(const QByteArray& tag, const QVector<quint32>& uids);

    // BODY.PEEK leaves the \Seen flag alone.
    static ImapCommand fetchMessage(const QByteArray& tag, quint32 uid);

    static ImapCommand logout(const QByteArray& tag);

    // Modified UTF-7 (RFC 3501 5.1.3), the wire form of a mailbox name.
    static QByteArray encodeMailboxName(const QString& name);
};

}  // namespace tide::net
