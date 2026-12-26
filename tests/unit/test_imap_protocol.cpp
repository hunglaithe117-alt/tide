#include <catch2/catch_test_macros.hpp>

#include <QByteArray>
#include <QString>

#include "net/imap_protocol.h"

using namespace tide::net;

namespace {

using Kind = ImapResponse::Kind;
using Status = ImapResponse::Status;

ImapResponse single(const QByteArray& wire) {
    ImapParser parser;
    REQUIRE(parser.feed(wire));
    std::optional<ImapResponse> response = parser.next();
    REQUIRE(response);
    CHECK_FALSE(parser.next());
    return *response;
}

ImapParseError errorFor(const QByteArray& wire, ImapLimits limits = {}) {
    ImapParser parser(limits);
    parser.feed(wire);
    return parser.error();
}

QByteArray joined(const std::optional<ImapCommand>& command) {
    REQUIRE(command);
    return command->pieces.join();
}

}  // namespace

TEST_CASE("test_status_responses", "[imap_protocol]") {
    ImapResponse r = single("* OK [UIDVALIDITY 3857529045] UIDs valid\r\n");
    CHECK(r.kind == Kind::Untagged);
    CHECK(r.status == Status::Ok);
    CHECK(r.code == "UIDVALIDITY");
    CHECK(r.codeArguments == "3857529045");

    r = single("T4 no [authenticationfailed] nope\r\n");
    CHECK(r.kind == Kind::Tagged);
    CHECK(r.tag == "T4");
    CHECK(r.status == Status::No);
    CHECK(r.code == "AUTHENTICATIONFAILED");

    CHECK(single("T4 BAD what\r\n").status == Status::Bad);
    CHECK(single("* BYE\r\n").status == Status::Bye);
    CHECK(single("* PREAUTH hi\r\n").status == Status::PreAuth);
    CHECK(single("+ ready\r\n").kind == Kind::Continuation);
    CHECK(single("+\r\n").kind == Kind::Continuation);
}

TEST_CASE("test_mailbox_data", "[imap_protocol]") {
    ImapResponse r = single("* 172 EXISTS\r\n");
    CHECK(r.name == "EXISTS");
    CHECK(r.number == 172);
    r = single("* SEARCH 2 84 4294967295\r\n");
    CHECK(r.searchHits == QVector<quint32>{2, 84, 4294967295U});
    CHECK(single("* SEARCH\r\n").searchHits.isEmpty());
    CHECK(single("* search 5 \r\n").searchHits == QVector<quint32>{5});
    CHECK(single("* CAPABILITY IMAP4rev1 IDLE\r\n").arguments == "IMAP4rev1 IDLE");
}

TEST_CASE("test_fetch_with_a_literal_body", "[imap_protocol]") {
    const ImapResponse r = single(
        "* 12 FETCH (FLAGS (\\Seen) UID 77 RFC822.SIZE 44 ENVELOPE (\"d\" {3}\r\na\r\n NIL "
        "((\"q\\\"t\" NIL \"x\" \"y\"))) BODY[] {9}\r\nab)\r\n{5}\r)\r\n");
    CHECK(r.name == "FETCH");
    CHECK(r.number == 12);
    CHECK(r.fetch.uid == 77U);
    CHECK(r.fetch.size == 44);
    CHECK(r.fetch.body == QByteArray("ab)\r\n{5}\r"));
}

TEST_CASE("test_fetch_body_variants", "[imap_protocol]") {
    CHECK(single("* 1 FETCH (UID 1 BODY[] \"tiny\")\r\n").fetch.body == QByteArray("tiny"));
    CHECK(single("* 1 FETCH (UID 1 BODY[] {0}\r\n)\r\n").fetch.body == QByteArray(""));
    CHECK_FALSE(single("* 1 FETCH (UID 1 BODY[] NIL)\r\n").fetch.body);
    const ImapResponse other = single("* 1 FETCH (BODY[HEADER.FIELDS (DATE)] {1}\r\nx UID 5)\r\n");
    CHECK_FALSE(other.fetch.body);
    CHECK(other.fetch.uid == 5U);
}

TEST_CASE("test_every_split_of_the_stream_parses_the_same", "[imap_protocol]") {
    const QByteArray wire =
        "* OK hello {7}\r\n"
        "* 1 FETCH (UID 9 BODY[] {6}\r\nx\r\n\r\ny)\r\n"
        "* SEARCH 1 2\r\n"
        "T1 OK done\r\n";
    const auto check = [](ImapParser& parser) {
        std::optional<ImapResponse> r = parser.next();
        REQUIRE(r);
        CHECK(r->status == Status::Ok);
        r = parser.next();
        REQUIRE(r);
        CHECK(r->fetch.body == QByteArray("x\r\n\r\ny"));
        r = parser.next();
        REQUIRE(r);
        CHECK(r->searchHits == QVector<quint32>{1, 2});
        r = parser.next();
        REQUIRE(r);
        CHECK(r->tag == "T1");
        CHECK_FALSE(parser.next());
    };
    for (qsizetype cut = 0; cut <= wire.size(); ++cut) {
        CAPTURE(cut);
        ImapParser parser;
        REQUIRE(parser.feed(wire.left(cut)));
        REQUIRE(parser.feed(wire.mid(cut)));
        check(parser);
    }
    ImapParser parser;
    for (const char c : wire) REQUIRE(parser.feed(QByteArrayView(&c, 1)));
    check(parser);
}

TEST_CASE("test_an_oversized_literal_is_refused_when_announced", "[imap_protocol]") {
    const ImapLimits limits{100, 1000};
    // None of the announced bytes have arrived yet.
    CHECK(errorFor("* 1 FETCH (BODY[] {101}\r\n", limits) == ImapParseError::LiteralTooLarge);
    CHECK(errorFor("* 1 FETCH (BODY[] {100}\r\n", limits) == ImapParseError::None);
    CHECK(errorFor("* 1 FETCH (BODY[] {4294967296}\r\n") == ImapParseError::LiteralTooLarge);
    CHECK(errorFor("* 1 FETCH (BODY[] {99999999999999999999999999}\r\n") ==
          ImapParseError::LiteralTooLarge);
    // Many literals share one budget.
    const QByteArray sixty(60, 'x');
    CHECK(errorFor("* 1 FETCH (A {60}\r\n" + sixty + " B {60}\r\n", limits) ==
          ImapParseError::LiteralTooLarge);
}

TEST_CASE("test_text_without_an_end_is_refused", "[imap_protocol]") {
    const ImapLimits limits{100, 1000};
    CHECK(errorFor(QByteArray(1000, 'a'), limits) == ImapParseError::None);
    CHECK(errorFor(QByteArray(1001, 'a'), limits) == ImapParseError::TextTooLong);
    // Empty literals cannot be used to grow a response forever.
    CHECK(errorFor("* 1 FETCH (" + QByteArray("{0}\r\n").repeated(300), limits) ==
          ImapParseError::TextTooLong);
}

TEST_CASE("test_malformed_responses_are_refused", "[imap_protocol]") {
    const QByteArray rows[] = {
        "\r\n",
        "T1\r\n",
        "* \r\n",
        "T1 FETCH\r\n",
        "T1 BYE\r\n",
        "* 99999999999 EXISTS\r\n",
        "* SEARCH 1 x\r\n",
        "* SEARCH 0\r\n",
        "* SEARCH -1\r\n",
        "* SEARCH 4294967296\r\n",
        "* 1 FETCH\r\n",
        "* 1 FETCH (UID 5\r\n",
        "* 1 FETCH (UID)\r\n",
        "* 1 FETCH (UID 0)\r\n",
        "* 1 FETCH (UID NIL)\r\n",
        "* 1 FETCH (UID 1 BODY[] \"open)\r\n",
        "* 1 FETCH (UID 1 RFC822.SIZE -5)\r\n",
        "* 1 FETCH " + QByteArray(5000, '(') + "\r\n",
    };
    for (const QByteArray& row : rows) {
        CAPTURE(row.left(60).toStdString());
        CHECK(errorFor(row) == ImapParseError::Malformed);
    }
}

TEST_CASE("test_responses_before_an_error_are_still_delivered", "[imap_protocol]") {
    ImapParser parser;
    CHECK_FALSE(parser.feed("* 3 EXISTS\r\n* SEARCH x\r\n* 4 EXISTS\r\n"));
    REQUIRE(parser.next());
    CHECK_FALSE(parser.next());
    CHECK_FALSE(parser.feed("* 5 EXISTS\r\n"));
    CHECK_FALSE(parser.next());
}

TEST_CASE("test_login_arguments_cannot_inject_a_command", "[imap_protocol]") {
    CHECK(joined(ImapCommands::login("T1", QStringLiteral("alice"), QStringLiteral("p w"))) ==
          "T1 LOGIN \"alice\" \"p w\"\r\n");
    CHECK(joined(ImapCommands::login("T1", QStringLiteral("a\"b"), QStringLiteral("c\\d"))) ==
          "T1 LOGIN \"a\\\"b\" \"c\\\\d\"\r\n");

    // A line break forces a counted literal, sent only after the server asks for it.
    const std::optional<ImapCommand> hostile =
        ImapCommands::login("T1", QStringLiteral("alice"), QStringLiteral("x\r\nT2 DELETE INBOX"));
    REQUIRE(hostile);
    REQUIRE(hostile->pieces.size() == 2);
    CHECK(hostile->pieces.at(0) == "T1 LOGIN \"alice\" {18}\r\n");
    CHECK(hostile->pieces.at(1) == "x\r\nT2 DELETE INBOX\r\n");

    const std::optional<ImapCommand> unicode =
        ImapCommands::login("T1", QStringLiteral("hùng"), QStringLiteral("mật khẩu"));
    REQUIRE(unicode);
    REQUIRE(unicode->pieces.size() == 3);
    CHECK(unicode->pieces.at(0) == "T1 LOGIN {5}\r\n");
    CHECK(unicode->pieces.at(1) == QByteArray("hùng {12}\r\n"));
    CHECK(unicode->pieces.at(2) == QByteArray("mật khẩu\r\n"));

    CHECK_FALSE(ImapCommands::login("T1", QStringLiteral("alice"), QString(QChar::Null)));
}

TEST_CASE("test_mailbox_names_use_modified_utf7", "[imap_protocol]") {
    CHECK(ImapCommands::encodeMailboxName(QStringLiteral("INBOX")) == "INBOX");
    CHECK(ImapCommands::encodeMailboxName(QStringLiteral("R&D")) == "R&-D");
    // The example of RFC 3501.
    CHECK(ImapCommands::encodeMailboxName(QString::fromUtf8("~peter/mail/台北/日本語")) ==
          "~peter/mail/&U,BTFw-/&ZeVnLIqe-");
    const QByteArray hostile =
        joined(ImapCommands::examine("T1", QStringLiteral("A\"\r\nT2 DELETE B")));
    CHECK(hostile.count("\r\n") == 1);
    CHECK(hostile.startsWith("T1 EXAMINE \"A\\\"&"));
}

TEST_CASE("test_read_commands", "[imap_protocol]") {
    CHECK(joined(ImapCommands::searchUidsFrom("T3", 43)) == "T3 UID SEARCH UID 43:*\r\n");
    CHECK(joined(ImapCommands::searchSequenceFrom("T3", 951)) == "T3 UID SEARCH 951:*\r\n");
    CHECK(joined(ImapCommands::fetchSizes("T4", {5, 9})) == "T4 UID FETCH 5,9 (RFC822.SIZE)\r\n");
    CHECK(joined(ImapCommands::fetchMessage("T5", 9)) ==
          "T5 UID FETCH 9 (ENVELOPE BODY.PEEK[])\r\n");
    CHECK(joined(ImapCommands::logout("T6")) == "T6 LOGOUT\r\n");
}
