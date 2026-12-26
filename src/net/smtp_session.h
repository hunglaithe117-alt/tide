// Sends one e-mail through the user's own mail server, over TLS.
#pragma once

#include <QByteArray>
#include <QByteArrayList>
#include <QFuture>
#include <QHostAddress>
#include <QHostInfo>
#include <QList>
#include <QObject>
#include <QPromise>
#include <QSslCertificate>
#include <QSslSocket>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <atomic>

#include "net/url_guard.h"

namespace tide::net {

enum class SmtpSecurity {
    ImplicitTls,  // TLS from the first byte, usually port 465.
    StartTls,     // Upgraded before anything private is sent, usually port 587.
    None          // Only ever used for a server on this machine.
};

struct SmtpSessionOptions {
    // allowPrivate mirrors `network.allow_local_feeds`.
    UrlPolicy policy;
    // Permits SmtpSecurity::None, and then only when the server's address is loopback.
    bool allowCleartextLoopback = false;
    int inactivityTimeoutMs = 30'000;
    int hardTimeoutMs = 120'000;
    // Tests only: replaces the system CA store. Certificates are verified either way.
    QList<QSslCertificate> caCertificatesForTests;
};

struct SmtpRequest {
    QString host;  // Name or address, without a scheme or port.
    quint16 port = 465;
    SmtpSecurity security = SmtpSecurity::ImplicitTls;
    QString username;  // Empty: the server needs no login.
    QString password;
    QString from;
    QStringList to;
    QByteArray message;  // From composeMail().
};

enum class SmtpStatus {
    Ok,
    InvalidRequest,  // Unusable host or address, cleartext to a remote server, a reused session.
    BlockedHost,     // Refused by UrlGuard.
    NetworkError,    // DNS, connection refused, connection lost.
    TlsError,        // No STARTTLS offered, or a certificate that does not verify.
    AuthError,       // The server rejected the login, or offers no method we can use.
    TemporaryError,  // 4xx: trying later can work.
    Rejected,        // 5xx: the server will not take this message.
    ProtocolError,
    Timeout,
    Canceled
};

const char* smtpStatusName(SmtpStatus status) noexcept;

struct SmtpResult {
    SmtpStatus status = SmtpStatus::NetworkError;
    int replyCode = 0;     // The server's code when it refused something.
    QString errorMessage;  // Never holds server text, addresses or credentials.
};

// Lives on, and never blocks, the thread it belongs to; that thread needs an event loop. A session
// is used once. Nothing is sent to anyone unless the server accepts every recipient.
class SmtpSession : public QObject {
    Q_OBJECT

public:
    explicit SmtpSession(SmtpSessionOptions options = {}, QObject* parent = nullptr);
    ~SmtpSession() override;

    // The future always gets a result; it finishes on the session's thread. Destroying the session
    // resolves it as Canceled.
    QFuture<SmtpResult> send(SmtpRequest request);

private:
    enum class State {
        Idle,
        Resolving,
        Connecting,
        Greeting,
        Ehlo,
        StartTls,
        Handshake,
        AuthPlain,
        AuthLogin,      // Waiting for the user name prompt.
        AuthLoginUser,  // Waiting for the password prompt.
        AuthLoginPassword,
        MailFrom,
        RcptTo,
        Data,
        Body,
        Done
    };

    void start();
    void onResolved(const QHostInfo& info);
    void connectToNextAddress();
    void onConnected();
    void onEncrypted();
    void onSocketError(QAbstractSocket::SocketError error);
    void onReadyRead();
    void handleReply(int code, const QByteArrayList& lines);
    void handleEhlo(const QByteArrayList& lines);
    void beginMail();
    void sendNextRecipient();
    void command(State next, const QByteArray& line);
    void refuse(int code);
    void finish(SmtpStatus status, const QString& message = {}, int code = 0);

    bool isCleartext() const { return request_.security == SmtpSecurity::None; }

    SmtpSessionOptions options_;
    SmtpRequest request_;
    QByteArray from_;
    QByteArrayList recipients_;  // Not yet announced to the server.
    std::atomic_bool used_ = false;
    State state_ = State::Idle;
    QList<QHostAddress> addresses_;
    QSslSocket* socket_ = nullptr;
    QTimer* inactivityTimer_ = nullptr;
    QTimer* hardTimer_ = nullptr;
    QByteArray buffer_;
    QByteArrayList replyLines_;
    QPromise<SmtpResult> promise_;
};

}  // namespace tide::net
