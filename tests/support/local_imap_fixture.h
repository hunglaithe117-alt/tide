// A scripted IMAPS server on 127.0.0.1 for tests.
//
// Its certificate and private key are generated for each test run, live only in a temporary
// directory and in memory, and are named "TEST ONLY". Nothing outside a test that is handed
// caCertificate() trusts them.
#pragma once

#include <QByteArray>
#include <QList>
#include <QObject>
#include <QSslCertificate>
#include <QSslKey>
#include <QSslServer>
#include <QVector>

#include <functional>
#include <optional>

namespace tide::test {

struct ImapTestIdentity {
    QSslCertificate certificate;
    QSslKey key;
};

// A fresh self-signed identity valid for `subjectAltName`, such as "DNS:localhost,IP:127.0.0.1".
ImapTestIdentity makeImapTestIdentity(const QByteArray& subjectAltName);

class LocalImapFixture : public QObject {
    Q_OBJECT

public:
    struct Message {
        quint32 uid = 0;
        QByteArray raw;
        std::optional<qint64> reportedSize = std::nullopt;  // Defaults to the real size.
    };

    // The mailbox the server offers. Change it between visits to simulate a live server.
    QByteArray username = "alice";
    QByteArray password = "s3cret";
    QByteArray mailbox = "INBOX";
    quint32 uidValidity = 100;
    QVector<Message> messages;

    QByteArray greeting = "* OK Fixture ready\r\n";
    int writeChunkBytes = 0;  // Above 0, replies leave in pieces of this size, one per event loop.

    // Called with each complete command, literals spliced in. A returned value is sent instead of
    // the normal reply, with "%TAG%" replaced; an empty one makes the server hang.
    std::function<std::optional<QByteArray>(const QByteArray& command)> script;

    LocalImapFixture();
    explicit LocalImapFixture(const ImapTestIdentity& identity);

    quint16 port() const { return server_.serverPort(); }
    QList<QSslCertificate> caCertificates() const { return {identity_.certificate}; }

    // Raw commands without the final line break, in order.
    const QList<QByteArray>& commands() const { return commands_; }
    // The same without tags and only the first word: "LOGIN", "EXAMINE", "UID SEARCH", ...
    QList<QByteArray> verbs() const;
    int connections() const { return connections_; }

private:
    void onConnection();
    void onReadyRead(QSslSocket* socket);
    void onCommand(QSslSocket* socket, const QByteArray& command);
    QByteArray reply(const QByteArray& tag, const QByteArray& rest);
    QByteArray fetchReply(const QByteArray& arguments) const;
    void write(QSslSocket* socket, const QByteArray& data);

    ImapTestIdentity identity_;
    QSslServer server_;
    QList<QByteArray> commands_;
    int connections_ = 0;
    QByteArray buffer_;   // Unparsed input of the current connection.
    QByteArray partial_;  // The current command, up to and including the literals received.
    qsizetype literalRemaining_ = 0;
};

}  // namespace tide::test
