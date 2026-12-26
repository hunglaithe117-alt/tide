// T4.1 (f): text handed to a UI setter goes through tr(). A literal in the call does not.
#include <catch2/catch_test_macros.hpp>

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QRegularExpression>
#include <QStringList>

namespace {

// The literals given straight to a setter that shows them. Only those with a letter count.
QStringList untranslated(const QString& source) {
    static const QRegularExpression call(QStringLiteral(
        R"(\b(setText|setWindowTitle|setTitle|addAction|addMenu|setToolTip|setStatusTip|)"
        R"(setPlaceholderText|setAccessibleName|setAccessibleDescription)\s*\(\s*)"
        R"((?:(?:QStringLiteral|QLatin1String|QString::fromUtf8|QString::fromLatin1)\s*\(\s*)?)"
        R"("((?:[^"\\]|\\.)*)\")"));
    // Escapes such as \u00B7 and placeholders such as %1 are not words.
    static const QRegularExpression notWords(QStringLiteral(R"(\\u[0-9A-Fa-f]{4}|\\.|%\d)"));
    static const QRegularExpression letter(QStringLiteral(R"(\p{L})"));
    static const QRegularExpression colour(QStringLiteral(R"(^#[0-9A-Fa-f]{6}$)"));
    QStringList found;
    auto matches = call.globalMatch(source);
    while (matches.hasNext()) {
        const auto match = matches.next();
        QString text = match.captured(2);
        text.remove(notWords);
        // The app's name and a colour value are the same in every language.
        if (text.contains(letter) && text != QStringLiteral("Tide") && !colour.match(text).hasMatch())
            found << match.captured(2);
    }
    return found;
}

}  // namespace

TEST_CASE("no UI setter in the app is given an untranslated literal", "[ui_strings]") {
    REQUIRE(untranslated(QStringLiteral("label->setText(\"Hello\");"))
            == QStringList{QStringLiteral("Hello")});
    REQUIRE(untranslated(QStringLiteral("menu.addAction(\n    QStringLiteral(\"Open\"));"))
            == QStringList{QStringLiteral("Open")});
    REQUIRE(untranslated(QStringLiteral("setText(tr(\"Hello\")); setText(\"%1 \\u00B7\");"))
                .isEmpty());

    int files = 0;
    QStringList offences;
    for (const char* directory : {"/src/ui", "/src/app"}) {
        QDirIterator it(QStringLiteral(TIDE_SOURCE_DIR) + QString::fromLatin1(directory),
                        {QStringLiteral("*.cpp"), QStringLiteral("*.h")}, QDir::Files,
                        QDirIterator::Subdirectories);
        while (it.hasNext()) {
            QFile file(it.next());
            REQUIRE(file.open(QIODevice::ReadOnly));
            ++files;
            for (const QString& text : untranslated(QString::fromUtf8(file.readAll()))) {
                offences << it.fileName() + QStringLiteral(": ") + text;
            }
        }
    }
    CHECK(files > 50);
    INFO(offences.join(u'\n').toStdString());
    CHECK(offences.isEmpty());
}
