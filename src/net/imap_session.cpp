#include "net/imap_session.h"

#include <QSslConfiguration>
#include <QUrl>

#include <algorithm>
#include <limits>
#include <utility>

#include "core/log.h"

namespace tide::net {
namespace {

constexpr qint64 kReadChunkBytes = 64LL * 1024;
constexpr int kLogoutTimeoutMs = 2'000;

// Headroom for ENVELOPE strings, which share the parser's budget with the message, and for servers
// that only estimate RFC822.SIZE.
constexpr qint64 kLiteralSlackBytes = 1024LL * 1024;

constexpr qsizetype kMaxSearchHits = 1'000'000;

}  // namespace

const char* imapStatusName(ImapStatus status) noexcept {
    switch (status) {
        case ImapStatus::Ok:
            return "ok";
        case ImapStatus::InvalidRequest:
            return "invalid_request";
        case ImapStatus::BlockedHost:
            return "blocked_host";
        case ImapStatus::NetworkError:
            return "network_error";
        case ImapStatus::TlsError:
            return "tls_error";
        case ImapStatus::AuthError:
            return "auth_error";
        case ImapStatus::MailboxError:
            return "mailbox_error";
        case ImapStatus::ServerError:
            return "server_error";
        case ImapStatus::ProtocolError:
            return "protocol_error";
        case ImapStatus::Timeout:
            return "timeout";
        case ImapStatus::Canceled:
            return "canceled";
    }
    return "unknown";
}

ImapSession::ImapSession(ImapSessionOptions options, QObject* parent)
    : QObject(parent),
      options_(std::move(options)),
      parser_(
          ImapLimits{options_.maxMessageBytes + kLiteralSlackBytes, ImapLimits{}.maxTextBytes}) {}

ImapSession::~ImapSession() {
    if (used_ && state_ != State::Done) {
        fail(ImapStatus::Canceled, QStringLiteral("The mail check was canceled"));
    }
}

QFuture<ImapFetchResult> ImapSession::fetchNew(ImapRequest request) {
    if (used_.exchange(true)) {
        ImapFetchResult refused;
        refused.status = ImapStatus::InvalidRequest;
        refused.uidValidity = request.uidValidity;
        refused.lastUid = request.lastUid;
        refused.errorMessage = QStringLiteral("This mail session was already used");
        QPromise<ImapFetchResult> promise;
        promise.start();
        promise.addResult(std::move(refused));
        promise.finish();
        return promise.future();
    }
    request_ = std::move(request);
    result_.uidValidity = request_.uidValidity;
    result_.lastUid = request_.lastUid;
    promise_.start();
    QFuture<ImapFetchResult> future = promise_.future();
    QMetaObject::invokeMethod(this, &ImapSession::start, Qt::QueuedConnection);
    return future;
}

void ImapSession::cancel() {
    QMetaObject::invokeMethod(
        this,
        [this] {
            if (used_) fail(ImapStatus::Canceled, QStringLiteral("The mail check was canceled"));
        },
        Qt::QueuedConnection);
}

void ImapSession::start() {
    if (state_ != State::Idle) return;  // Canceled first.
    state_ = State::Resolving;

    // Created here rather than in the constructor so that they belong to the session's thread.
    inactivityTimer_ = new QTimer(this);
    inactivityTimer_->setSingleShot(true);
    inactivityTimer_->setInterval(options_.inactivityTimeoutMs);
    connect(inactivityTimer_, &QTimer::timeout, this, &ImapSession::onTimeout);
    hardTimer_ = new QTimer(this);
    hardTimer_->setSingleShot(true);
    connect(hardTimer_, &QTimer::timeout, this, &ImapSession::onTimeout);
    inactivityTimer_->start();
    hardTimer_->start(options_.hardTimeoutMs);

    // UrlGuard speaks URLs. A strict QUrl also refuses a host with a path, port or space in it.
    QUrl url;
    url.setScheme(QStringLiteral("https"));
    url.setHost(request_.host.trimmed(), QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty()) {
        fail(ImapStatus::InvalidRequest, QStringLiteral("The mail server name is not valid"));
        return;
    }
    if (request_.username.isEmpty() || request_.port == 0) {
        fail(ImapStatus::InvalidRequest, QStringLiteral("Enter a user name and a port"));
        return;
    }
    if (UrlGuard::check(url, options_.policy) != UrlVerdict::Allowed) {
        fail(ImapStatus::BlockedHost, QStringLiteral("The mail server address is not allowed"));
        return;
    }
    request_.host = url.host(QUrl::FullyEncoded);

    QHostAddress literal;
    if (literal.setAddress(request_.host)) {
        addresses_ = {literal};
        connectToNextAddress();
        return;
    }
    lookupId_ = QHostInfo::lookupHost(request_.host, this, &ImapSession::onResolved);
}

void ImapSession::onResolved(const QHostInfo& info) {
    if (state_ != State::Resolving) return;
    lookupId_ = -1;
    if (info.error() != QHostInfo::NoError || info.addresses().isEmpty()) {
        fail(ImapStatus::NetworkError, QStringLiteral("The mail server was not found"));
        return;
    }
    addresses_ = info.addresses();
    // One bad address condemns the name: a public server has no reason to list a private one.
    for (const QHostAddress& address : std::as_const(addresses_)) {
        if (UrlGuard::checkAddress(address, options_.policy) != UrlVerdict::Allowed) {
            fail(ImapStatus::BlockedHost, QStringLiteral("The mail server address is not allowed"));
            return;
        }
    }
    connectToNextAddress();
}

void ImapSession::connectToNextAddress() {
    state_ = State::Connecting;
    if (socket_ != nullptr) {
        socket_->disconnect(this);
        socket_->deleteLater();
    }
    socket_ = new QSslSocket(this);
    // Leaves a fast server waiting in the kernel instead of filling memory.
    socket_->setReadBufferSize(4 * kReadChunkBytes);

    QSslConfiguration tls = QSslConfiguration::defaultConfiguration();
    tls.setProtocol(QSsl::TlsV1_2OrLater);
    tls.setPeerVerifyMode(QSslSocket::VerifyPeer);
    if (!options_.caCertificatesForTests.isEmpty()) {
        tls.setCaCertificates(options_.caCertificatesForTests);
    }
    socket_->setSslConfiguration(tls);

    connect(socket_, &QSslSocket::encrypted, this, &ImapSession::onEncrypted);
    connect(socket_, &QSslSocket::readyRead, this, &ImapSession::onReadyRead);
    connect(socket_, &QAbstractSocket::errorOccurred, this, &ImapSession::onSocketError);

    // Connect to the address that was checked, not to the name: a second lookup could return a
    // different one. The certificate is still verified against the name.
    const QHostAddress address = addresses_.takeFirst();
    inactivityTimer_->start();
    socket_->connectToHostEncrypted(address.toString(), request_.port, request_.host);
}

void ImapSession::onEncrypted() {
    if (state_ != State::Connecting) return;
    state_ = State::Greeting;
    inactivityTimer_->start();
}

void ImapSession::onSocketError(QAbstractSocket::SocketError error) {
    if (state_ == State::Done) return;
    // The last bytes can arrive together with the close.
    if (socket_->isEncrypted()) onReadyRead();
    if (state_ == State::Done) return;
    if (state_ == State::Logout) {
        complete();
        return;
    }
    if (error == QAbstractSocket::SslHandshakeFailedError ||
        error == QAbstractSocket::SslInternalError ||
        error == QAbstractSocket::SslInvalidUserDataError) {
        fail(ImapStatus::TlsError,
             QStringLiteral("A secure connection to the mail server could not be verified"));
        return;
    }
    if (state_ == State::Connecting && !addresses_.isEmpty()) {
        connectToNextAddress();
        return;
    }
    fail(ImapStatus::NetworkError, state_ == State::Connecting
                                       ? QStringLiteral("The mail server could not be reached")
                                       : QStringLiteral("The mail server closed the connection"));
}

void ImapSession::onReadyRead() {
    while (state_ != State::Done && socket_->bytesAvailable() > 0) {
        const QByteArray chunk = socket_->read(kReadChunkBytes);
        if (chunk.isEmpty()) return;
        inactivityTimer_->start(state_ == State::Logout ? kLogoutTimeoutMs
                                                        : options_.inactivityTimeoutMs);
        const bool healthy = parser_.feed(chunk);
        while (state_ != State::Done) {
            std::optional<ImapResponse> response = parser_.next();
            if (!response) break;
            handle(*response);
        }
        if (healthy || state_ == State::Done) continue;
        if (state_ == State::Logout) {
            complete();
        } else if (state_ == State::Body && parser_.error() == ImapParseError::LiteralTooLarge) {
            // The size the server reported was too small. Step over the message, or every later
            // visit would stop here as well. The stream cannot be resumed.
            skip(wanted_.front());
            result_.moreAvailable = true;
            result_.status = ImapStatus::Ok;
            complete();
        } else {
            fail(ImapStatus::ProtocolError,
                 QStringLiteral("The mail server sent a reply that could not be understood"));
        }
    }
}

void ImapSession::onTimeout() {
    if (state_ == State::Logout) {
        complete();
        return;
    }
    fail(ImapStatus::Timeout, QStringLiteral("The mail server took too long to answer"));
}

void ImapSession::handle(ImapResponse& response) {
    if (state_ == State::Greeting) {
        handleGreeting(response);
        return;
    }
    switch (response.kind) {
        case ImapResponse::Kind::Continuation:
            if (unsent_.empty()) {
                fail(ImapStatus::ProtocolError,
                     QStringLiteral("The mail server sent an unexpected reply"));
                return;
            }
            sendNextPiece();
            return;
        case ImapResponse::Kind::Untagged:
            handleUntagged(response);
            return;
        case ImapResponse::Kind::Tagged:
            if (response.tag != tag_) {
                fail(ImapStatus::ProtocolError,
                     QStringLiteral("The mail server sent an unexpected reply"));
                return;
            }
            unsent_.clear();  // A server may refuse a command before its literal is sent.
            handleCompletion(response);
            return;
    }
}

void ImapSession::handleGreeting(const ImapResponse& response) {
    if (response.kind == ImapResponse::Kind::Untagged) {
        if (response.status == ImapResponse::Status::Ok) {
            login();
            return;
        }
        if (response.status == ImapResponse::Status::PreAuth) {
            examine();
            return;
        }
        if (response.status == ImapResponse::Status::Bye) {
            fail(ImapStatus::ServerError, QStringLiteral("The mail server refused the connection"));
            return;
        }
    }
    fail(ImapStatus::ProtocolError, QStringLiteral("The server does not speak IMAP"));
}

void ImapSession::handleUntagged(ImapResponse& response) {
    if (response.status == ImapResponse::Status::Bye && state_ != State::Logout) {
        fail(ImapStatus::ServerError, QStringLiteral("The mail server ended the session"));
        return;
    }
    if (response.name == "EXISTS") {
        messageCount_ = response.number;
    } else if (state_ == State::Examine && response.code == "UIDVALIDITY") {
        bool ok = false;
        const quint32 value = response.codeArguments.toUInt(&ok);
        serverUidValidity_ = ok ? value : 0;
    } else if (state_ == State::Search && response.name == "SEARCH") {
        hits_ += response.searchHits;
        if (hits_.size() > kMaxSearchHits) {
            fail(ImapStatus::ProtocolError,
                 QStringLiteral("The mail server sent an endless list of messages"));
        }
    } else if (response.name == "FETCH" && response.fetch.uid) {
        ImapFetchItem& item = response.fetch;
        if (state_ == State::Sizes && item.size && hits_.contains(*item.uid)) {
            sizes_.insert(*item.uid, *item.size);
        }
        // A server may volunteer flag changes for other messages at any time.
        if (state_ == State::Body && item.body && *item.uid == wanted_.front()) {
            body_ = std::move(item.body);
        }
    }
}

void ImapSession::handleCompletion(const ImapResponse& response) {
    if (state_ == State::Logout) {
        complete();
        return;
    }
    if (response.status != ImapResponse::Status::Ok) {
        // Codes that mean "not now" rather than "wrong password" (RFC 5530).
        const bool temporary = response.code == "UNAVAILABLE" || response.code == "INUSE" ||
                               response.code == "LIMIT" || response.code == "SERVERBUG";
        const bool refused = response.status == ImapResponse::Status::No && !temporary;
        if (state_ == State::Login && refused) {
            fail(ImapStatus::AuthError, QStringLiteral("The mail server rejected the login"));
        } else if (state_ == State::Examine && refused) {
            fail(ImapStatus::MailboxError, QStringLiteral("The mailbox could not be opened"));
        } else {
            fail(ImapStatus::ServerError, QStringLiteral("The mail server reported an error"));
        }
        return;
    }
    switch (state_) {
        case State::Login:
            examine();
            return;
        case State::Examine:
            search();
            return;
        case State::Search:
            selectHits();
            return;
        case State::Sizes:
            selectBySize();
            return;
        case State::Body:
            finishBody();
            return;
        case State::Idle:
        case State::Resolving:
        case State::Connecting:
        case State::Greeting:
        case State::Logout:
        case State::Done:
            return;
    }
}

void ImapSession::login() {
    const std::optional<ImapCommand> command =
        ImapCommands::login(nextTag(), request_.username, request_.password);
    if (!command) {
        fail(ImapStatus::InvalidRequest,
             QStringLiteral("The user name or password contains a character that cannot be sent"));
        return;
    }
    send(State::Login, *command);
}

void ImapSession::examine() {
    send(State::Examine, ImapCommands::examine(nextTag(), request_.mailbox));
}

void ImapSession::search() {
    if (serverUidValidity_ == 0) {
        fail(ImapStatus::ProtocolError,
             QStringLiteral("The mail server does not support stable message numbers"));
        return;
    }
    result_.uidValidityChanged =
        request_.uidValidity != 0 && request_.uidValidity != serverUidValidity_;
    // UIDs are only comparable under one UIDVALIDITY.
    if (request_.uidValidity != serverUidValidity_) result_.lastUid = 0;
    result_.uidValidity = serverUidValidity_;
    resync_ = result_.lastUid == 0;

    if (messageCount_ == 0 || result_.lastUid == std::numeric_limits<quint32>::max()) {
        leave();
        return;
    }
    if (!resync_) {
        send(State::Search, ImapCommands::searchUidsFrom(nextTag(), result_.lastUid + 1));
        return;
    }
    // Asking by position keeps the reply short however large the mailbox is.
    const quint32 newest = static_cast<quint32>(options_.maxMessages);
    const quint32 first = messageCount_ > newest ? messageCount_ - newest + 1 : 1;
    send(State::Search, ImapCommands::searchSequenceFrom(nextTag(), first));
}

void ImapSession::selectHits() {
    std::sort(hits_.begin(), hits_.end());
    hits_.erase(std::unique(hits_.begin(), hits_.end()), hits_.end());
    // "n:*" always includes the last message, even when its UID is below n.
    hits_.erase(hits_.begin(), std::upper_bound(hits_.begin(), hits_.end(), result_.lastUid));
    if (hits_.size() > options_.maxMessages) {
        if (resync_) {
            hits_.remove(0, hits_.size() - options_.maxMessages);
        } else {
            // The oldest first, so the cursor never jumps over unread mail.
            hits_.resize(options_.maxMessages);
            result_.moreAvailable = true;
        }
    }
    if (hits_.isEmpty()) {
        leave();
        return;
    }
    send(State::Sizes, ImapCommands::fetchSizes(nextTag(), hits_));
}

void ImapSession::selectBySize() {
    wanted_.assign(hits_.cbegin(), hits_.cend());
    fetchNextBody();
}

void ImapSession::fetchNextBody() {
    while (!wanted_.empty()) {
        const quint32 uid = wanted_.front();
        const auto size = sizes_.constFind(uid);
        // No size means the message was deleted since the search.
        if (size == sizes_.cend() || *size > options_.maxMessageBytes) {
            skip(uid);
            continue;
        }
        if (!result_.messages.isEmpty() && *size > options_.maxTotalBytes - totalBytes_) {
            result_.moreAvailable = true;
            break;
        }
        body_.reset();
        send(State::Body, ImapCommands::fetchMessage(nextTag(), uid));
        return;
    }
    leave();
}

void ImapSession::finishBody() {
    const quint32 uid = wanted_.front();
    if (!body_) {
        skip(uid);
    } else {
        totalBytes_ += body_->size();
        result_.messages.append(ImapMessage{uid, std::move(*body_)});
        result_.lastUid = uid;
        wanted_.pop_front();
    }
    fetchNextBody();
}

void ImapSession::skip(quint32 uid) {
    ++result_.skippedMessages;
    result_.lastUid = uid;
    wanted_.pop_front();
}

void ImapSession::send(State state, const ImapCommand& command) {
    state_ = state;
    unsent_.assign(command.pieces.cbegin(), command.pieces.cend());
    sendNextPiece();
}

void ImapSession::sendNextPiece() {
    socket_->write(unsent_.front());
    unsent_.pop_front();
}

QByteArray ImapSession::nextTag() {
    tag_ = QByteArrayLiteral("T") + QByteArray::number(++tagCounter_);
    return tag_;
}

void ImapSession::leave() {
    result_.status = ImapStatus::Ok;
    send(State::Logout, ImapCommands::logout(nextTag()));
    // The result is already complete, so a server that never answers may only delay it briefly.
    inactivityTimer_->start(std::min(kLogoutTimeoutMs, options_.inactivityTimeoutMs));
}

void ImapSession::fail(ImapStatus status, const QString& message) {
    if (state_ == State::Done) return;
    result_.status = status;
    result_.errorMessage = message;
    complete();
}

void ImapSession::complete() {
    if (state_ == State::Done) return;
    state_ = State::Done;
    if (lookupId_ >= 0) QHostInfo::abortHostLookup(lookupId_);
    if (inactivityTimer_ != nullptr) inactivityTimer_->stop();
    if (hardTimer_ != nullptr) hardTimer_->stop();
    if (socket_ != nullptr) {
        socket_->disconnect(this);
        socket_->abort();
    }
    request_.password.clear();
    unsent_.clear();

    core::Logger::get("net")->log(
        result_.status == ImapStatus::Ok ? spdlog::level::info : spdlog::level::warn,
        "imap status={} messages={} skipped={}", imapStatusName(result_.status),
        result_.messages.size(), result_.skippedMessages);

    promise_.addResult(std::move(result_));
    promise_.finish();
}

}  // namespace tide::net
