#include "net/smtp_session.h"

#include <QSslConfiguration>
#include <QUrl>

#include <utility>

#include "net/smtp_message.h"

namespace tide::net {
namespace {

// Replies are short. The limits only stop a hostile server from filling memory.
constexpr qsizetype kMaxLineBytes = 4096;
constexpr qsizetype kMaxReplyLines = 128;
constexpr qsizetype kMaxCredentialBytes = 4096;

}  // namespace

const char* smtpStatusName(SmtpStatus status) noexcept {
    switch (status) {
        case SmtpStatus::Ok:
            return "ok";
        case SmtpStatus::InvalidRequest:
            return "invalid_request";
        case SmtpStatus::BlockedHost:
            return "blocked_host";
        case SmtpStatus::NetworkError:
            return "network_error";
        case SmtpStatus::TlsError:
            return "tls_error";
        case SmtpStatus::AuthError:
            return "auth_error";
        case SmtpStatus::TemporaryError:
            return "temporary_error";
        case SmtpStatus::Rejected:
            return "rejected";
        case SmtpStatus::ProtocolError:
            return "protocol_error";
        case SmtpStatus::Timeout:
            return "timeout";
        case SmtpStatus::Canceled:
            return "canceled";
    }
    return "unknown";
}

SmtpSession::SmtpSession(SmtpSessionOptions options, QObject* parent)
    : QObject(parent), options_(std::move(options)) {}

SmtpSession::~SmtpSession() {
    if (used_) finish(SmtpStatus::Canceled, QStringLiteral("Sending was canceled"));
}

QFuture<SmtpResult> SmtpSession::send(SmtpRequest request) {
    if (used_.exchange(true)) {
        QPromise<SmtpResult> refused;
        refused.start();
        refused.addResult(SmtpResult{SmtpStatus::InvalidRequest, 0,
                                     QStringLiteral("This mail session was already used")});
        refused.finish();
        return refused.future();
    }
    request_ = std::move(request);
    promise_.start();
    QFuture<SmtpResult> future = promise_.future();
    QMetaObject::invokeMethod(this, &SmtpSession::start, Qt::QueuedConnection);
    return future;
}

void SmtpSession::start() {
    state_ = State::Resolving;
    inactivityTimer_ = new QTimer(this);
    hardTimer_ = new QTimer(this);
    for (QTimer* timer : {inactivityTimer_, hardTimer_}) {
        timer->setSingleShot(true);
        connect(timer, &QTimer::timeout, this, [this] {
            finish(SmtpStatus::Timeout, QStringLiteral("The mail server took too long to answer"));
        });
    }
    inactivityTimer_->start(options_.inactivityTimeoutMs);
    hardTimer_->start(options_.hardTimeoutMs);

    // UrlGuard speaks URLs. A strict QUrl also refuses a host with a path, port or space in it.
    QUrl url;
    url.setScheme(QStringLiteral("https"));
    url.setHost(request_.host.trimmed(), QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty() || request_.port == 0) {
        finish(SmtpStatus::InvalidRequest, QStringLiteral("The mail server name is not valid"));
        return;
    }
    const std::optional<QByteArray> from = envelopeAddress(request_.from);
    for (const QString& address : std::as_const(request_.to)) {
        if (const std::optional<QByteArray> to = envelopeAddress(address)) recipients_.append(*to);
    }
    if (!from || request_.to.isEmpty() || recipients_.size() != request_.to.size()) {
        finish(SmtpStatus::InvalidRequest, QStringLiteral("An e-mail address is not valid"));
        return;
    }
    from_ = *from;
    // AUTH PLAIN separates its fields with NUL.
    if (request_.username.contains(QChar::Null) || request_.password.contains(QChar::Null) ||
        request_.username.toUtf8().size() > kMaxCredentialBytes ||
        request_.password.toUtf8().size() > kMaxCredentialBytes) {
        finish(SmtpStatus::InvalidRequest,
               QStringLiteral("The user name or password is not valid"));
        return;
    }
    if (isCleartext() && !options_.allowCleartextLoopback) {
        finish(SmtpStatus::InvalidRequest,
               QStringLiteral("Mail is only sent over a secure connection"));
        return;
    }
    if (UrlGuard::check(url, options_.policy) != UrlVerdict::Allowed) {
        finish(SmtpStatus::BlockedHost, QStringLiteral("The mail server address is not allowed"));
        return;
    }
    request_.host = url.host(QUrl::FullyEncoded);

    QHostAddress literal;
    if (literal.setAddress(request_.host)) {
        addresses_ = {literal};
        connectToNextAddress();
        return;
    }
    QHostInfo::lookupHost(request_.host, this, &SmtpSession::onResolved);
}

void SmtpSession::onResolved(const QHostInfo& info) {
    if (state_ != State::Resolving) return;
    if (info.error() != QHostInfo::NoError || info.addresses().isEmpty()) {
        finish(SmtpStatus::NetworkError, QStringLiteral("The mail server was not found"));
        return;
    }
    addresses_ = info.addresses();
    for (const QHostAddress& address : std::as_const(addresses_)) {
        if (UrlGuard::checkAddress(address, options_.policy) != UrlVerdict::Allowed) {
            finish(SmtpStatus::BlockedHost,
                   QStringLiteral("The mail server address is not allowed"));
            return;
        }
    }
    connectToNextAddress();
}

void SmtpSession::connectToNextAddress() {
    state_ = State::Connecting;
    if (socket_ != nullptr) {
        socket_->disconnect(this);
        socket_->deleteLater();
        socket_ = nullptr;
    }
    // Connect to the address that was checked, not to the name: a second lookup could return a
    // different one. The certificate is still verified against the name.
    const QHostAddress address = addresses_.takeFirst();
    if (isCleartext() && !address.isLoopback()) {
        finish(SmtpStatus::InvalidRequest,
               QStringLiteral("Mail is only sent over a secure connection"));
        return;
    }

    socket_ = new QSslSocket(this);
    socket_->setReadBufferSize(64LL * 1024);
    QSslConfiguration tls = QSslConfiguration::defaultConfiguration();
    tls.setProtocol(QSsl::TlsV1_2OrLater);
    tls.setPeerVerifyMode(QSslSocket::VerifyPeer);
    if (!options_.caCertificatesForTests.isEmpty()) {
        tls.setCaCertificates(options_.caCertificatesForTests);
    }
    socket_->setSslConfiguration(tls);

    connect(socket_, &QSslSocket::connected, this, &SmtpSession::onConnected);
    connect(socket_, &QSslSocket::encrypted, this, &SmtpSession::onEncrypted);
    connect(socket_, &QSslSocket::readyRead, this, &SmtpSession::onReadyRead);
    connect(socket_, &QAbstractSocket::errorOccurred, this, &SmtpSession::onSocketError);
    // A long upload is progress too.
    connect(socket_, &QSslSocket::bytesWritten, this, [this] {
        if (state_ != State::Done) inactivityTimer_->start();
    });

    inactivityTimer_->start();
    if (request_.security == SmtpSecurity::ImplicitTls) {
        socket_->connectToHostEncrypted(address.toString(), request_.port, request_.host);
    } else {
        socket_->setPeerVerifyName(request_.host);
        socket_->connectToHost(address, request_.port);
    }
}

void SmtpSession::onConnected() {
    if (state_ == State::Connecting && request_.security != SmtpSecurity::ImplicitTls) {
        state_ = State::Greeting;
    }
}

void SmtpSession::onEncrypted() {
    if (state_ == State::Connecting) {
        state_ = State::Greeting;
    } else if (state_ == State::Handshake) {
        // What the server said before TLS could have been altered on the way, so ask again.
        command(State::Ehlo, "EHLO [127.0.0.1]");
    }
}

void SmtpSession::onSocketError(QAbstractSocket::SocketError error) {
    if (state_ == State::Done) return;
    // The last reply can arrive together with the close.
    onReadyRead();
    if (state_ == State::Done) return;
    if (error == QAbstractSocket::SslHandshakeFailedError ||
        error == QAbstractSocket::SslInternalError ||
        error == QAbstractSocket::SslInvalidUserDataError) {
        finish(SmtpStatus::TlsError,
               QStringLiteral("A secure connection to the mail server could not be verified"));
        return;
    }
    if (state_ == State::Connecting && !addresses_.isEmpty()) {
        connectToNextAddress();
        return;
    }
    finish(SmtpStatus::NetworkError,
           state_ == State::Connecting ? QStringLiteral("The mail server could not be reached")
                                       : QStringLiteral("The mail server closed the connection"));
}

void SmtpSession::onReadyRead() {
    // Bytes that arrive before or during a handshake belong to TLS.
    const auto readable = [this] {
        return state_ != State::Done && state_ != State::Handshake && state_ != State::Connecting;
    };
    if (!readable()) return;
    inactivityTimer_->start();
    buffer_ += socket_->readAll();
    while (readable()) {
        const qsizetype end = buffer_.indexOf('\n');
        if (end < 0 ? buffer_.size() > kMaxLineBytes : end > kMaxLineBytes) {
            finish(SmtpStatus::ProtocolError, QStringLiteral("The server does not speak SMTP"));
            return;
        }
        if (end < 0) return;
        QByteArray line = buffer_.left(end);
        buffer_.remove(0, end + 1);
        if (line.endsWith('\r')) line.chop(1);

        bool numeric = false;
        const int code = line.left(3).toInt(&numeric);
        const char separator = line.size() > 3 ? line.at(3) : ' ';
        if (!numeric || code < 200 || code > 599 || (separator != ' ' && separator != '-') ||
            replyLines_.size() >= kMaxReplyLines) {
            finish(SmtpStatus::ProtocolError, QStringLiteral("The server does not speak SMTP"));
            return;
        }
        replyLines_.append(line.mid(4));
        if (separator == ' ') handleReply(code, std::exchange(replyLines_, {}));
    }
}

void SmtpSession::handleReply(int code, const QByteArrayList& lines) {
    switch (state_) {
        case State::Greeting:
            if (code != 220) return refuse(code);
            // An address literal: the computer's name is nobody else's business.
            command(State::Ehlo, "EHLO [127.0.0.1]");
            return;
        case State::Ehlo:
            if (code != 250) return refuse(code);
            handleEhlo(lines);
            return;
        case State::StartTls:
            if (code != 220) {
                finish(SmtpStatus::TlsError,
                       QStringLiteral("The mail server does not offer a secure connection"), code);
                return;
            }
            // Text sent ahead of the handshake is unprotected; accepting it later as if it were
            // encrypted would let an attacker inject replies.
            if (!buffer_.isEmpty()) {
                finish(SmtpStatus::ProtocolError,
                       QStringLiteral("The mail server sent an unexpected reply"));
                return;
            }
            state_ = State::Handshake;
            socket_->startClientEncryption();
            return;
        case State::AuthLogin:
            if (code == 334) {
                command(State::AuthLoginUser, request_.username.toUtf8().toBase64());
                return;
            }
            break;
        case State::AuthLoginUser:
            if (code == 334) {
                command(State::AuthLoginPassword, request_.password.toUtf8().toBase64());
                return;
            }
            break;
        case State::AuthPlain:
        case State::AuthLoginPassword:
            if (code == 235) {
                beginMail();
                return;
            }
            break;
        case State::MailFrom:
            if (code != 250) return refuse(code);
            sendNextRecipient();
            return;
        case State::RcptTo:
            if (code != 250 && code != 251) return refuse(code);
            if (!recipients_.isEmpty()) {
                sendNextRecipient();
            } else {
                command(State::Data, "DATA");
            }
            return;
        case State::Data:
            if (code != 354) return refuse(code);
            state_ = State::Body;
            socket_->write(smtpDataPayload(request_.message));
            return;
        case State::Body:
            if (code != 250) return refuse(code);
            socket_->write("QUIT\r\n");
            finish(SmtpStatus::Ok);
            return;
        case State::Idle:
        case State::Resolving:
        case State::Connecting:
        case State::Handshake:
        case State::Done:
            return;  // onReadyRead() reads nothing in these states.
    }
    // A failed login. 4xx means the server has a problem, not the password.
    if (code / 100 == 4) return refuse(code);
    finish(SmtpStatus::AuthError,
           QStringLiteral("The mail server did not accept the user name or password"), code);
}

void SmtpSession::handleEhlo(const QByteArrayList& lines) {
    bool startTls = false;
    QByteArrayList methods;
    for (const QByteArray& line : lines) {
        const QByteArrayList words = line.toUpper().simplified().split(' ');
        if (words.first() == "STARTTLS") startTls = true;
        if (words.first() == "AUTH") methods += words.mid(1);
        // An old spelling that some servers still use.
        if (words.first().startsWith("AUTH=")) methods.append(words.first().mid(5));
    }

    if (request_.security != SmtpSecurity::None && !socket_->isEncrypted()) {
        if (!startTls) {
            // Going on without it would hand the password to whoever removed the offer.
            finish(SmtpStatus::TlsError,
                   QStringLiteral("The mail server does not offer a secure connection"));
            return;
        }
        command(State::StartTls, "STARTTLS");
        return;
    }
    if (request_.username.isEmpty()) {
        beginMail();
        return;
    }
    if (methods.contains("PLAIN")) {
        QByteArray credentials(1, '\0');
        credentials += request_.username.toUtf8();
        credentials += '\0';
        credentials += request_.password.toUtf8();
        command(State::AuthPlain, "AUTH PLAIN " + credentials.toBase64());
    } else if (methods.contains("LOGIN")) {
        command(State::AuthLogin, "AUTH LOGIN");
    } else {
        finish(SmtpStatus::AuthError,
               QStringLiteral("The mail server offers no login method Tide supports"));
    }
}

void SmtpSession::beginMail() { command(State::MailFrom, "MAIL FROM:<" + from_ + '>'); }

void SmtpSession::sendNextRecipient() {
    command(State::RcptTo, "RCPT TO:<" + recipients_.takeFirst() + '>');
}

void SmtpSession::command(State next, const QByteArray& line) {
    state_ = next;
    socket_->write(line + "\r\n");
}

void SmtpSession::refuse(int code) {
    if (code / 100 == 4) {
        finish(SmtpStatus::TemporaryError,
               QStringLiteral("The mail server is not accepting messages right now (code %1)")
                   .arg(code),
               code);
    } else {
        finish(SmtpStatus::Rejected,
               QStringLiteral("The mail server refused the message (code %1)").arg(code), code);
    }
}

void SmtpSession::finish(SmtpStatus status, const QString& message, int code) {
    if (state_ == State::Done) return;
    state_ = State::Done;
    if (inactivityTimer_ != nullptr) inactivityTimer_->stop();
    if (hardTimer_ != nullptr) hardTimer_->stop();
    if (socket_ != nullptr) {
        socket_->disconnect(this);
        if (status == SmtpStatus::Ok) {
            socket_->disconnectFromHost();  // Sends the pending QUIT first.
        } else {
            socket_->abort();
        }
    }
    promise_.addResult(SmtpResult{status, code, message});
    promise_.finish();
}

}  // namespace tide::net
