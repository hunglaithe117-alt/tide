// Runs every generated MATCH expression through a real FTS5 table: the parser promises that no
// input can produce a syntax error.
#include <cstddef>
#include <cstdint>

#include <sqlite3.h>

#include "core/search_query.h"

namespace {

sqlite3* database() {
    static sqlite3* handle = [] {
        sqlite3* opened = nullptr;
        if (sqlite3_open(":memory:", &opened) != SQLITE_OK
            || sqlite3_exec(opened, "CREATE VIRTUAL TABLE f USING fts5(title, body)", nullptr,
                            nullptr, nullptr) != SQLITE_OK) {
            __builtin_trap();
        }
        return opened;
    }();
    return handle;
}

void mustMatch(const QString& expression) {
    if (expression.isEmpty()) return;
    static sqlite3_stmt* statement = [] {
        sqlite3_stmt* prepared = nullptr;
        if (sqlite3_prepare_v2(database(), "SELECT rowid FROM f WHERE f MATCH ?1", -1, &prepared,
                               nullptr) != SQLITE_OK) {
            __builtin_trap();
        }
        return prepared;
    }();
    const QByteArray utf8 = expression.toUtf8();
    sqlite3_bind_text(statement, 1, utf8.constData(), static_cast<int>(utf8.size()),
                      SQLITE_TRANSIENT);
    if (sqlite3_step(statement) != SQLITE_DONE) __builtin_trap();
    sqlite3_reset(statement);
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    tide::core::SearchParseContext context;
    context.now = 1'800'000'000;
    context.zone = QTimeZone(QTimeZone::UTC);
    const tide::core::SearchQuery query = tide::core::parseSearchQuery(
            QString::fromUtf8(reinterpret_cast<const char*>(data), static_cast<qsizetype>(size)),
            context);
    mustMatch(query.matchExpression);
    mustMatch(query.excludedMatch());
    return 0;
}
