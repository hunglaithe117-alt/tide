#include <catch2/catch_test_macros.hpp>

#include <QByteArray>
#include <QElapsedTimer>
#include <QString>

#include "core/mime_decoder.h"

using tide::core::MimeDecoder;
using tide::core::MimeMessage;

namespace {

QByteArray crlf(QByteArray text) {
    return text.replace("\n", "\r\n");
}

MimeMessage decode(const QByteArray& text) {
    return MimeDecoder::decode(crlf(text));
}

QString header(const char* value) {
    return MimeDecoder::decodeHeaderText(value);
}

}  // namespace

TEST_CASE("test_a_newsletter_with_both_alternatives", "[mime_decoder]") {
    const MimeMessage message = decode(
        "From: =?UTF-8?Q?B=E1=BA=A3n_tin=2C_tu=E1=BA=A7n?= <news@example.com>\n"
        "Subject: =?UTF-8?B?VGnhur9uZyBWaeG7h3Q=?= weekly\n"
        "Date: Tue, 1 Jul 2003 10:52:37 +0200\n"
        "Message-ID: <abc.123@example.com>\n"
        "MIME-Version: 1.0\n"
        "Content-Type: multipart/alternative;\n"
        " boundary=\"=_b;1\"\n"
        "\n"
        "preamble\n"
        "--=_b;1\n"
        "Content-Type: text/plain; charset=utf-8\n"
        "\n"
        "plain\n"
        "--=_b;1\n"
        "Content-Type: text/html; charset=\"utf-8\"\n"
        "Content-Transfer-Encoding: quoted-printable\n"
        "\n"
        "<p>Ch=C3=A0o b=\n"
        "=E1=BA=A1n 1=3D1</p>\n"
        "--=_b;1--\n"
        "epilogue\n");
    CHECK(message.fromName == QStringLiteral("Bản tin, tuần"));
    CHECK(message.fromAddress == QStringLiteral("news@example.com"));
    CHECK(message.subject == QStringLiteral("Tiếng Việt weekly"));
    CHECK(message.messageId == QStringLiteral("abc.123@example.com"));
    CHECK(message.hasDate);
    CHECK(message.date == 1057049557);
    CHECK_FALSE(message.htmlFromPlainText);
    CHECK(message.html.trimmed() == QStringLiteral("<p>Chào bạn 1=1</p>"));
}

TEST_CASE("test_transfer_encodings", "[mime_decoder]") {
    CHECK(decode("Content-Type: text/html\nContent-Transfer-Encoding: BASE64\n\n"
                 "PGI+aGk8\nL2I+\n")
              .html == QStringLiteral("<b>hi</b>"));
    // Blanks at a line end were added in transit; a broken escape stays as text.
    CHECK(decode("Content-Type: text/html\nContent-Transfer-Encoding: quoted-printable\n\n"
                 "a  \nb=3dc=\n d =ZZ =4")
              .html == QStringLiteral("a\nb=c d =ZZ =4"));
    CHECK(decode("Content-Type: text/html\nContent-Transfer-Encoding: 8bit\n\nviệt").html ==
          QStringLiteral("việt"));
}

TEST_CASE("test_charsets", "[mime_decoder]") {
    const auto html = [](const QByteArray& type, const QByteArray& body) {
        return MimeDecoder::decode("Content-Type: " + type + "\r\n\r\n" + body).html;
    };
    CHECK(html("text/html; charset=iso-8859-1", "caf\xe9 \x93q\x94") == QStringLiteral("café “q”"));
    CHECK(html("text/html; charset=iso-8859-2", "\xb1") == QStringLiteral("ą"));
    CHECK(html("text/html; charset=koi8-r", "\xc1") == QStringLiteral("а"));
    CHECK(html("text/html; charset=shift_jis", "\x93\xfa\x96\x7b") == QStringLiteral("日本"));
    // Missing, wrong and unknown labels.
    CHECK(html("text/html", "caf\xe9") == QStringLiteral("café"));
    CHECK(html("text/html; charset=us-ascii", "vi\xe1\xbb\x87t") == QStringLiteral("việt"));
    CHECK(html("text/html; charset=no-such", "caf\xe9") == QStringLiteral("café"));
    CHECK(html("text/html", "<meta charset=\"koi8-r\">\xc1").endsWith(QStringLiteral("а")));
}

TEST_CASE("test_plain_text_is_escaped_into_paragraphs", "[mime_decoder]") {
    const MimeMessage message = decode("Subject: x\n\n1 < 2 & \"q\"\n<script>\n\n\nnext\n");
    CHECK(message.htmlFromPlainText);
    CHECK(message.html == QStringLiteral("<p>1 &lt; 2 &amp; &quot;q&quot;<br>&lt;script&gt;</p>"
                                         "<p>next</p>"));
    CHECK(decode("Content-Type: text/plain; format=flowed\n\none \ntwo\nthree\n").html ==
          QStringLiteral("<p>one two<br>three</p>"));
}

TEST_CASE("test_the_message_is_found_inside_nested_parts", "[mime_decoder]") {
    const QByteArray nested =
        "Content-Type: multipart/mixed; boundary=out\n\n"
        "--out\n"
        "Content-Type: multipart/related; boundary=out2\n\n"
        "--out2\n"
        "Content-Type: multipart/alternative; boundary=\"in ner\"\n\n"
        "--in ner\n\nplain\n"
        "--in ner\nContent-Type: text/html\n\n<p>real</p>\n"
        "--in ner--\n"
        "--out2\nContent-Type: image/png\nContent-Transfer-Encoding: base64\n\nAAAA\n"
        "--out2--\n"
        "--out\nContent-Type: text/html\n\n<p>footer</p>\n"
        "--out--\n";
    CHECK(decode(nested).html.trimmed() == QStringLiteral("<p>real</p>"));
}

TEST_CASE("test_attachments_are_ignored", "[mime_decoder]") {
    const MimeMessage message = decode(
        "Content-Type: multipart/mixed; boundary=b\n\n"
        "--b\nContent-Type: text/html\nContent-Disposition: ATTACHMENT; filename=a.html\n\nbad\n"
        "--b\nContent-Type: message/rfc822\n\nContent-Type: text/html\n\nbad\n"
        "--b\nContent-Type: text/calendar\n\nbad\n"
        "--b\nContent-Type: text/plain\n\ngood\n"
        "--b--\n");
    CHECK(message.html == QStringLiteral("<p>good</p>"));
}

TEST_CASE("test_an_empty_html_part_does_not_hide_the_text", "[mime_decoder]") {
    const MimeMessage message = decode(
        "Content-Type: multipart/alternative; boundary=b\n\n"
        "--b\n\ntext\n--b\nContent-Type: text/html\n\n  \n--b--\n");
    CHECK(message.html == QStringLiteral("<p>text</p>"));
}

TEST_CASE("test_broken_structure_degrades_to_what_is_readable", "[mime_decoder]") {
    CHECK(decode("").html.isEmpty());
    CHECK_FALSE(decode("").hasDate);
    CHECK(decode("Subject: only headers").subject == QStringLiteral("only headers"));
    CHECK(decode("Content-Type: multipart/mixed\n\nno boundary\n").html.isEmpty());
    CHECK(decode("Content-Type: multipart/mixed; boundary=b\n\nnever used\n").html.isEmpty());
    // Cut off before the closing delimiter.
    CHECK(decode("Content-Type: multipart/mixed; boundary=b\n\n--b\n\nhalf a mess").html ==
          QStringLiteral("<p>half a mess</p>"));
    CHECK(decode("Content-Type: multipart/mixed; boundary=b\n\n--b").html.isEmpty());
    CHECK(MimeDecoder::decode("Subject: bare\nX\n\nline feeds\n").html ==
          QStringLiteral("<p>line feeds</p>"));
}

TEST_CASE("test_encoded_words", "[mime_decoder]") {
    CHECK(header("plain") == QStringLiteral("plain"));
    CHECK(header("=?utf-8?q?a_b=5F?= c") == QStringLiteral("a b_ c"));
    CHECK(header("=?ISO-8859-1?Q?caf=E9?=") == QStringLiteral("café"));
    CHECK(header("=?utf-8*vi?B?dmnhu4d0?=") == QStringLiteral("việt"));
    // Blanks between encoded words vanish; blanks next to plain text stay.
    CHECK(header("=?utf-8?Q?a?=  =?utf-8?Q?b?= c =?utf-8?Q?d?=") == QStringLiteral("ab c d"));
    // One character split between two words.
    CHECK(header("=?utf-8?Q?vi=E1=BB?= =?UTF-8?Q?=87t?=") == QStringLiteral("việt"));
    CHECK(header("=?utf-8?Q?=E1=BB=87?= =?iso-8859-1?Q?=E9?=") == QStringLiteral("ệé"));
    // Not encoded words.
    CHECK(header("=?utf-8?X?abc?=") == QStringLiteral("=?utf-8?X?abc?="));
    CHECK(header("a =? b") == QStringLiteral("a =? b"));
    CHECK(header("=?utf-8?Q?open") == QStringLiteral("=?utf-8?Q?open"));
    CHECK(header("=?") == QStringLiteral("=?"));
    // Raw bytes outside ASCII.
    CHECK(header("vi\xe1\xbb\x87t") == QStringLiteral("việt"));
    CHECK(header("caf\xe9") == QStringLiteral("café"));
    // Encoded line breaks and NULs do not survive.
    CHECK(header("=?utf-8?Q?a=0D=0Ab=00c?=") == QStringLiteral("a b c"));
    CHECK(MimeDecoder::decodeHeaderText(QByteArray(10'000, 'x')).size() == 4096);
}

TEST_CASE("test_from_headers", "[mime_decoder]") {
    struct Row {
        const char* from;
        const char* name;
        const char* address;
    };
    const Row rows[] = {
        {"a@b.example", "", "a@b.example"},
        {"<a@b.example>", "", "a@b.example"},
        {"News Desk <a@b.example>", "News Desk", "a@b.example"},
        {"\"Doe, \\\"J\\\" <x>\" <a@b.example>, Other <o@b.example>", "Doe, \"J\" <x>",
         "a@b.example"},
        {"a@b.example (Desk (night))", "Desk (night)", "a@b.example"},
        {"a@b.example, c@d.example", "", "a@b.example"},
        {"Nobody", "Nobody", ""},
        {"\"open <a@b.example>", "", "open <a@b.example>"},
        {"", "", ""},
    };
    for (const Row& row : rows) {
        CAPTURE(row.from);
        const MimeMessage message = decode("From: " + QByteArray(row.from) + "\n\nx");
        CHECK(message.fromName == QString::fromUtf8(row.name));
        CHECK(message.fromAddress == QString::fromUtf8(row.address));
    }
}

TEST_CASE("test_dates", "[mime_decoder]") {
    struct Row {
        const char* date;
        qint64 expected;  // 0: rejected.
    };
    const Row rows[] = {
        {"Thu, 01 Jan 1970 00:00:01 +0000", 1},
        {"Fri, 21 Nov 1997 09:55:06 -0600", 880127706},
        {"21 Nov 97 09:55 -0600 (CST)", 880127700},
        {"Fri, 21 Nov 1997 09:55:06 CST", 880127706},
        {"Fri, 21 Nov 1997 15:55:06 GMT", 880127706},
        {"Fri, 21 Nov 1997 15:55:06", 880127706},
        {"Sat, 31 Dec 2016 23:59:60 +0000", 1483228799},
        {"Fri, 31 Feb 1997 09:55:06 -0600", 0},
        {"Fri, 21 Foo 1997 09:55:06 -0600", 0},
        {"Fri, 21 Nov 1997 25:55:06 -0600", 0},
        {"Fri, 21 Nov 1997 09:55:06 +9999", 0},
        {"yesterday", 0},
        {"", 0},
    };
    for (const Row& row : rows) {
        CAPTURE(row.date);
        const MimeMessage message = decode("Date: " + QByteArray(row.date) + "\n\nx");
        CHECK(message.hasDate == (row.expected != 0));
        CHECK(message.date == row.expected);
    }
}

TEST_CASE("test_hostile_messages_finish_quickly", "[mime_decoder]") {
    QElapsedTimer timer;
    timer.start();

    QByteArray deep;
    for (int i = 0; i < 2'000; ++i) {
        const QByteArray boundary = "b" + QByteArray::number(i);
        deep += "Content-Type: multipart/mixed; boundary=" + boundary + "\n\n--" + boundary + "\n";
    }
    CHECK(decode(deep + "\nbottom").html.isEmpty());

    QByteArray wide = "Content-Type: multipart/mixed; boundary=b\n\n";
    wide += QByteArray("--b\nContent-Type: image/png\n\nx\n").repeated(100'000);
    CHECK(decode(wide).html.isEmpty());

    decode("Subject: " + QByteArray("=?a?B?x").repeated(200'000) + "\n\nx");
    decode("From: " + QByteArray("(").repeated(500'000) + "\n\nx");
    decode("Date: " + QByteArray(" ").repeated(500'000) + "\n\nx");
    decode(QByteArray("X: y\n z\n").repeated(200'000) + "\nx");
    decode("Content-Type: text/html\n\n" + QByteArray("<meta ").repeated(200'000));
    CHECK(timer.elapsed() < 5'000);
}
