#include "support/local_imap_fixture.h"

#include <QFile>
#include <QProcess>
#include <QSslConfiguration>
#include <QSslSocket>
#include <QTemporaryDir>
#include <QTimer>

#include <algorithm>
#include <stdexcept>

namespace tide::test {
namespace {

const ImapTestIdentity& sharedIdentity() {
    static const ImapTestIdentity identity = makeImapTestIdentity("DNS:localhost,IP:127.0.0.1");
    return identity;
}

QByteArray readAll(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) throw std::runtime_error("cannot read test identity");
    return file.readAll();
}

// Reads one astring; `text` moves past it.
QByteArray takeString(QByteArray& text) {
    text = text.trimmed();
    if (!text.startsWith('"')) {
        const qsizetype space = text.indexOf(' ');
        const QByteArray word = space < 0 ? text : text.left(space);
        text = space < 0 ? QByteArray() : text.mid(space + 1);
        return word;
    }
    QByteArray out;
    qsizetype i = 1;
    for (; i < text.size() && text.at(i) != '"'; ++i) {
        if (text.at(i) == '\\') ++i;
        out.append(text.at(i));
    }
    text = text.mid(i + 1);
    return out;
}

}  // namespace

ImapTestIdentity makeImapTestIdentity(const QByteArray& subjectAltName) {
    const QTemporaryDir dir;
    const QString config = dir.filePath(QStringLiteral("openssl.cnf"));
    const QString keyPath = dir.filePath(QStringLiteral("TEST-ONLY.key"));
    const QString certPath = dir.filePath(QStringLiteral("TEST-ONLY.crt"));
    QFile file(config);
    if (!file.open(QIODevice::WriteOnly)) throw std::runtime_error("cannot write openssl.cnf");
    file.write(
        "[req]\ndistinguished_name=dn\nx509_extensions=ext\nprompt=no\n"
        "[dn]\nCN=Tide TEST ONLY - do not trust\n"
        "[ext]\nbasicConstraints=critical,CA:TRUE\nsubjectAltName=" +
        subjectAltName + "\n");
    file.close();

    // Part of macOS, so the tests need no extra tool.
    QProcess openssl;
    openssl.start(QStringLiteral("/usr/bin/openssl"),
                  {QStringLiteral("req"), QStringLiteral("-x509"), QStringLiteral("-newkey"),
                   QStringLiteral("rsa:2048"), QStringLiteral("-nodes"), QStringLiteral("-sha256"),
                   QStringLiteral("-days"), QStringLiteral("2"), QStringLiteral("-config"), config,
                   QStringLiteral("-keyout"), keyPath, QStringLiteral("-out"), certPath});
    if (!openssl.waitForFinished(30'000) || openssl.exitCode() != 0) {
        throw std::runtime_error("openssl failed: " + openssl.readAllStandardError().toStdString());
    }
    ImapTestIdentity identity{QSslCertificate(readAll(certPath)),
                              QSslKey(readAll(keyPath), QSsl::Rsa)};
    if (identity.certificate.isNull() || identity.key.isNull()) {
        throw std::runtime_error("the generated test identity does not load");
    }
    return identity;
}

LocalImapFixture::LocalImapFixture() : LocalImapFixture(sharedIdentity()) {}

LocalImapFixture::LocalImapFixture(const ImapTestIdentity& identity) : identity_(identity) {
    QSslConfiguration tls = QSslConfiguration::defaultConfiguration();
    tls.setLocalCertificate(identity_.certificate);
    tls.setPrivateKey(identity_.key);
    tls.setPeerVerifyMode(QSslSocket::VerifyNone);
    server_.setSslConfiguration(tls);
    connect(&server_, &QSslServer::pendingConnectionAvailable, this,
            &LocalImapFixture::onConnection);
    if (!server_.listen(QHostAddress::LocalHost)) {
        throw std::runtime_error("the IMAP fixture cannot listen");
    }
}

QList<QByteArray> LocalImapFixture::verbs() const {
    QList<QByteArray> out;
    for (const QByteArray& command : commands_) {
        const QList<QByteArray> words = command.split(' ');
        const QByteArray verb = words.value(1);
        out.append(verb == "UID" ? verb + ' ' + words.value(2) : verb);
    }
    return out;
}

void LocalImapFixture::onConnection() {
    auto* socket = qobject_cast<QSslSocket*>(server_.nextPendingConnection());
    if (socket == nullptr) return;
    ++connections_;
    buffer_.clear();
    partial_.clear();
    literalRemaining_ = 0;
    connect(socket, &QSslSocket::readyRead, this, [this, socket] { onReadyRead(socket); });
    connect(socket, &QSslSocket::disconnected, socket, &QObject::deleteLater);
    write(socket, greeting);
}

void LocalImapFixture::onReadyRead(QSslSocket* socket) {
    buffer_ += socket->readAll();
    while (!buffer_.isEmpty()) {
        if (literalRemaining_ > 0) {
            const qsizetype take = std::min(literalRemaining_, buffer_.size());
            partial_ += buffer_.left(take);
            buffer_.remove(0, take);
            literalRemaining_ -= take;
            continue;
        }
        const qsizetype end = buffer_.indexOf("\r\n");
        if (end < 0) return;
        const QByteArray line = buffer_.left(end);
        buffer_.remove(0, end + 2);
        partial_ += line;
        if (line.endsWith('}')) {
            const qsizetype open = line.lastIndexOf('{');
            literalRemaining_ = line.mid(open + 1, line.size() - open - 2).toLongLong();
            partial_ += "\r\n";
            write(socket, "+ go on\r\n");
            continue;
        }
        onCommand(socket, std::exchange(partial_, {}));
    }
}

void LocalImapFixture::onCommand(QSslSocket* socket, const QByteArray& command) {
    commands_.append(command);
    const qsizetype space = command.indexOf(' ');
    const QByteArray tag = command.left(space);
    if (script) {
        if (std::optional<QByteArray> scripted = script(command)) {
            write(socket, scripted->replace("%TAG%", tag));
            return;
        }
    }
    write(socket, reply(tag, command.mid(space + 1)));
}

QByteArray LocalImapFixture::reply(const QByteArray& tag, const QByteArray& rest) {
    if (rest.startsWith("LOGIN ")) {
        QByteArray arguments = rest.mid(6);
        const QByteArray user = takeString(arguments);
        const QByteArray pass = takeString(arguments);
        // Echoes the credentials, as careless servers do.
        return user == username && pass == password
                   ? tag + " OK Logged in\r\n"
                   : tag + " NO [AUTHENTICATIONFAILED] Bad login " + user + ' ' + pass + "\r\n";
    }
    if (rest.startsWith("EXAMINE ")) {
        QByteArray arguments = rest.mid(8);
        if (takeString(arguments) != mailbox) return tag + " NO No such mailbox\r\n";
        return "* FLAGS (\\Seen)\r\n* " + QByteArray::number(messages.size()) +
               " EXISTS\r\n* 0 RECENT\r\n* OK [UIDVALIDITY " + QByteArray::number(uidValidity) +
               "] UIDs valid\r\n" + tag + " OK [READ-ONLY] done\r\n";
    }
    if (rest.startsWith("UID SEARCH ")) {
        const bool byUid = rest.startsWith("UID SEARCH UID ");
        const quint32 first = rest.mid(byUid ? 15 : 11).chopped(2).toUInt();
        QByteArray hits = "* SEARCH";
        for (qsizetype i = 0; i < messages.size(); ++i) {
            const quint32 value = byUid ? messages.at(i).uid : static_cast<quint32>(i + 1);
            // RFC 3501: "n:*" covers the last message even if n is beyond it.
            if (value >= first || i == messages.size() - 1) {
                hits += ' ' + QByteArray::number(messages.at(i).uid);
            }
        }
        return hits + "\r\n" + tag + " OK done\r\n";
    }
    if (rest.startsWith("UID FETCH ")) return fetchReply(rest.mid(10)) + tag + " OK done\r\n";
    if (rest == "LOGOUT") return "* BYE bye\r\n" + tag + " OK done\r\n";
    return tag + " BAD Unsupported\r\n";
}

QByteArray LocalImapFixture::fetchReply(const QByteArray& arguments) const {
    const qsizetype space = arguments.indexOf(' ');
    const QList<QByteArray> uids = arguments.left(space).split(',');
    const QByteArray items = arguments.mid(space + 1);
    QByteArray out;
    for (qsizetype i = 0; i < messages.size(); ++i) {
        const Message& message = messages.at(i);
        const QByteArray uid = QByteArray::number(message.uid);
        if (!uids.contains(uid)) continue;
        out += "* " + QByteArray::number(i + 1) + " FETCH (UID " + uid;
        if (items == "(RFC822.SIZE)") {
            out += " RFC822.SIZE " +
                   QByteArray::number(message.reportedSize.value_or(message.raw.size())) + ")\r\n";
        } else {
            out +=
                " ENVELOPE (NIL {7}\r\nsubject ((NIL NIL \"a\" \"b.example\")) NIL NIL NIL NIL "
                "NIL NIL \"<id>\") BODY[] {" +
                QByteArray::number(message.raw.size()) + "}\r\n" + message.raw + ")\r\n";
        }
    }
    return out;
}

void LocalImapFixture::write(QSslSocket* socket, const QByteArray& data) {
    if (writeChunkBytes <= 0 || data.size() <= writeChunkBytes) {
        socket->write(data);
        return;
    }
    socket->write(data.left(writeChunkBytes));
    socket->flush();
    QTimer::singleShot(0, socket,
                       [this, socket, rest = data.mid(writeChunkBytes)] { write(socket, rest); });
}

}  // namespace tide::test
