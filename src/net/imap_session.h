// One read-only visit to an IMAP mailbox: connect over TLS, collect messages newer than a cursor,
// leave. The mailbox is opened with EXAMINE and bodies are read with PEEK, so nothing on the
// server changes.
#pragma once

#include <QByteArray>
#include <QFuture>
#include <QHash>
#include <QHostAddress>
#include <QHostInfo>
#include <QList>
#include <QObject>
#include <QPromise>
#include <QSslCertificate>
#include <QSslSocket>
#include <QString>
#include <QTimer>
#include <QVector>

#include <atomic>
#include <deque>
#include <optional>

#include "net/imap_protocol.h"
#include "net/url_guard.h"

namespace tide::net {

struct ImapSessionOptions {
    // allowPrivate mirrors `network.allow_local_feeds`.
    UrlPolicy policy;
    int inactivityTimeoutMs = 20'000;
    int hardTimeoutMs = 60'000;
    int maxMessages = 50;
    qint64 maxMessageBytes = 10LL * 1024 * 1024;
    qint64 maxTotalBytes = 50LL * 1024 * 1024;
    // Tests only: replaces the system CA store. Certificates are verified either way.
    QList<QSslCertificate> caCertificatesForTests;
};

struct ImapRequest {
    QString host;  // Name or address, without a scheme or port.
    quint16 port = 993;
    QString username;
    QString password;
    QString mailbox = QStringLiteral("INBOX");
    // The cursor from the previous result; zeros on the first visit.
    quint32 uidValidity = 0;
    quint32 lastUid = 0;
};

enum class ImapStatus {
    Ok,
    InvalidRequest,  // Unusable host, empty user name, NUL in a credential, or a reused session.
    BlockedHost,     // Refused by UrlGuard.
    NetworkError,    // DNS, connection refused, connection lost.
    TlsError,        // Includes a certificate that does not verify.
    AuthError,       // The server rejected the login.
    MailboxError,    // The server refused to open the mailbox.
    ServerError,     // The server reported a failure that is not about the credentials.
    ProtocolError,
    Timeout,
    Canceled
};

const char* imapStatusName(ImapStatus status) noexcept;

struct ImapMessage {
    quint32 uid = 0;
    QByteArray raw;  // The RFC 5322 message.
};

struct ImapFetchResult {
    ImapStatus status = ImapStatus::NetworkError;

    // Oldest first. A visit that fails midway still returns what it already has.
    QVector<ImapMessage> messages;

    // The cursor to store with `messages`. Valid whatever the status: it equals the request's
    // cursor until the mailbox was opened, and never moves past a message that was not delivered,
    // unless that message is counted in skippedMessages.
    quint32 uidValidity = 0;
    quint32 lastUid = 0;

    // The server renumbered the mailbox, so the newest messages were read again. Expect articles
    // that are already stored.
    bool uidValidityChanged = false;
    bool moreAvailable = false;  // A limit was reached; the next visit continues from the cursor.
    int skippedMessages = 0;     // Larger than maxMessageBytes, or gone from the server.
    QString errorMessage;        // Never holds server text or credentials.
};

// Lives on, and never blocks, the thread it belongs to; that thread needs an event loop. Create it
// without a parent and moveToThread() it to run elsewhere, and destroy it on that thread. A
// session is used once.
class ImapSession : public QObject {
    Q_OBJECT

public:
    explicit ImapSession(ImapSessionOptions options = {}, QObject* parent = nullptr);
    ~ImapSession() override;

    // May be called from any thread. The future always gets a result; it finishes on the session's
    // thread. Destroying the session resolves it as Canceled.
    QFuture<ImapFetchResult> fetchNew(ImapRequest request);

    // May be called from any thread once fetchNew() has returned.
    void cancel();

private:
    enum class State {
        Idle,
        Resolving,
        Connecting,
        Greeting,
        Login,
        Examine,
        Search,
        Sizes,
        Body,
        Logout,
        Done
    };

    void start();
    void onResolved(const QHostInfo& info);
    void connectToNextAddress();
    void onEncrypted();
    void onSocketError(QAbstractSocket::SocketError error);
    void onReadyRead();
    void onTimeout();

    void handle(ImapResponse& response);
    void handleGreeting(const ImapResponse& response);
    void handleUntagged(ImapResponse& response);
    void handleCompletion(const ImapResponse& response);

    void login();
    void examine();
    void search();
    void selectHits();
    void selectBySize();
    void fetchNextBody();
    void finishBody();
    void skip(quint32 uid);

    void send(State state, const ImapCommand& command);
    void sendNextPiece();
    QByteArray nextTag();

    void leave();
    void fail(ImapStatus status, const QString& message);
    void complete();

    const ImapSessionOptions options_;
    std::atomic<bool> used_{false};
    ImapRequest request_;
    QPromise<ImapFetchResult> promise_;
    ImapFetchResult result_;

    State state_ = State::Idle;
    QList<QHostAddress> addresses_;
    int lookupId_ = -1;
    QSslSocket* socket_ = nullptr;
    QTimer* inactivityTimer_ = nullptr;
    QTimer* hardTimer_ = nullptr;
    ImapParser parser_;

    int tagCounter_ = 0;
    QByteArray tag_;                 // The command in flight.
    std::deque<QByteArray> unsent_;  // Its pieces that wait for a continuation response.
    quint32 messageCount_ = 0;       // EXISTS
    quint32 serverUidValidity_ = 0;
    bool resync_ = false;  // Read the newest messages instead of those after a cursor.
    QVector<quint32> hits_;
    QHash<quint32, qint64> sizes_;
    std::deque<quint32> wanted_;      // Bodies still to fetch, ascending.
    std::optional<QByteArray> body_;  // Arrived for wanted_.front().
    qint64 totalBytes_ = 0;
};

}  // namespace tide::net
