// Reads checked-in fixtures.
#pragma once

#include <catch2/catch_test_macros.hpp>

#include <QByteArray>
#include <QFile>
#include <QString>

namespace tide::test {

// `name` is relative to tests/corpus, e.g. "feeds/rss20.xml".
inline QByteArray readCorpus(const char* name) {
    QFile file(QStringLiteral(TIDE_SOURCE_DIR "/tests/corpus/") + QString::fromLatin1(name));
    INFO("fixture " << name);
    REQUIRE(file.open(QIODevice::ReadOnly));
    return file.readAll();
}

}  // namespace tide::test
