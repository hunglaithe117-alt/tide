#!/usr/bin/env bash
# T0.2 link probe: prove the Homebrew Qt prefix and the five Conan libraries compile, link,
# and run in one binary before any product target exists.
#
# Usage: bash scripts/probe_link.sh [preset]   (default: conan-debug)
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PRESET="${1:-conan-debug}"

case "$PRESET" in
  conan-debug)   BUILD_SUBDIR="Debug";       BUILD_TYPE="Debug";   CONAN_DIR="build" ;;
  conan-release) BUILD_SUBDIR="Release";     BUILD_TYPE="Release"; CONAN_DIR="build" ;;
  conan-asan)    BUILD_SUBDIR="Asan/Debug";  BUILD_TYPE="Debug";   CONAN_DIR="build/Asan" ;;
  conan-tsan)    BUILD_SUBDIR="Tsan/Debug";  BUILD_TYPE="Debug";   CONAN_DIR="build/Tsan" ;;
  *) echo "probe_link: unknown preset '$PRESET'" >&2; exit 2 ;;
esac

QT_PREFIX="${TIDE_QT_PREFIX:-/opt/homebrew/opt/qt}"
TOOLCHAIN="$ROOT/build/$BUILD_SUBDIR/generators/conan_toolchain.cmake"
WORK="$ROOT/build/probe"

if [[ ! -f "$TOOLCHAIN" ]]; then
  echo "probe_link: missing $TOOLCHAIN" >&2
  echo "probe_link: run 'conan install . -of $CONAN_DIR -s build_type=$BUILD_TYPE --build=missing' first" >&2
  exit 2
fi
if [[ ! -f "$QT_PREFIX/lib/cmake/Qt6/Qt6Config.cmake" ]]; then
  echo "probe_link: no Qt6Config.cmake under TIDE_QT_PREFIX='$QT_PREFIX'" >&2
  exit 2
fi

mkdir -p "$WORK"

cat > "$WORK/CMakeLists.txt" <<'CMAKE'
cmake_minimum_required(VERSION 3.25)
project(tide_probe LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT DEFINED TIDE_QT_PREFIX)
  message(FATAL_ERROR "probe: -DTIDE_QT_PREFIX is required")
endif()
list(PREPEND CMAKE_PREFIX_PATH "${TIDE_QT_PREFIX}")

find_package(Qt6 REQUIRED COMPONENTS Widgets)
get_filename_component(_expected_qt "${TIDE_QT_PREFIX}/lib/cmake/Qt6Core" REALPATH)
get_filename_component(_actual_qt "${Qt6Core_DIR}" REALPATH)
if(NOT _actual_qt STREQUAL _expected_qt)
  message(FATAL_ERROR "probe: Qt6 resolved outside TIDE_QT_PREFIX (${Qt6Core_DIR})")
endif()
find_package(SQLite3 REQUIRED)
find_package(libxml2 REQUIRED)
find_package(lexbor REQUIRED)
find_package(spdlog REQUIRED)

add_executable(probe main.cpp)
target_link_libraries(probe PRIVATE
  Qt6::Widgets SQLite::SQLite3 LibXml2::LibXml2 lexbor::lexbor_static spdlog::spdlog)
CMAKE

cat > "$WORK/main.cpp" <<'CPP'
// One binary that includes and calls every dependency the product links (T0.2).
#include <QApplication>
#include <QLabel>
#include <QtGlobal>

#include <sqlite3.h>
#include <libxml/parser.h>
#include <lexbor/html/html.h>
#include <spdlog/spdlog.h>

#include <cstdio>
#include <cstring>

namespace {

int fail(const char* what) {
    std::fprintf(stderr, "probe: FAIL %s\n", what);
    return 1;
}

int check_fts5() {
    if (sqlite3_compileoption_used("ENABLE_FTS5") != 1) {
        return fail("sqlite3 built without ENABLE_FTS5");
    }

    sqlite3* db = nullptr;
    if (sqlite3_open(":memory:", &db) != SQLITE_OK) {
        return fail("sqlite3_open");
    }
    const char* ddl = "CREATE VIRTUAL TABLE t USING fts5(body);";
    if (sqlite3_exec(db, ddl, nullptr, nullptr, nullptr) != SQLITE_OK) {
        sqlite3_close(db);
        return fail("CREATE VIRTUAL TABLE ... fts5");
    }
    if (sqlite3_exec(db, "INSERT INTO t(body) VALUES('hello tide');", nullptr, nullptr, nullptr)
        != SQLITE_OK) {
        sqlite3_close(db);
        return fail("fts5 insert");
    }
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT count(*) FROM t WHERE t MATCH 'tide';", -1, &stmt,
                           nullptr) != SQLITE_OK) {
        sqlite3_close(db);
        return fail("fts5 prepare");
    }
    const int rows = sqlite3_step(stmt) == SQLITE_ROW ? sqlite3_column_int(stmt, 0) : 0;
    sqlite3_finalize(stmt);
    sqlite3_close(db);
    return rows == 1 ? 0 : fail("fts5 match returned no row");
}

int check_libxml2() {
    const char* xml = "<rss><channel/></rss>";
    xmlDocPtr doc = xmlReadMemory(xml, static_cast<int>(std::strlen(xml)), nullptr, nullptr, 0);
    if (doc == nullptr) {
        return fail("xmlReadMemory");
    }
    xmlFreeDoc(doc);
    return 0;
}

int check_lexbor() {
    lxb_html_document_t* doc = lxb_html_document_create();
    if (doc == nullptr) {
        return fail("lxb_html_document_create");
    }
    lxb_html_document_destroy(doc);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    if (QStringLiteral("probe").isEmpty()) {
        return fail("QtWidgets");
    }

    if (check_fts5() != 0 || check_libxml2() != 0 || check_lexbor() != 0) {
        return 1;
    }

    std::printf("qt=%s sqlite=%s libxml2=%s spdlog=%d.%d.%d fts5=1\n", qVersion(),
                sqlite3_libversion(), LIBXML_DOTTED_VERSION, SPDLOG_VER_MAJOR,
                SPDLOG_VER_MINOR, SPDLOG_VER_PATCH);
    return 0;
}
CPP

echo "probe_link: configuring $WORK (preset $PRESET)"
cmake -S "$WORK" -B "$WORK/out" -G "Unix Makefiles" \
  -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
  -DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN" \
  -DTIDE_QT_PREFIX="$QT_PREFIX" \
  -DCMAKE_EXPORT_COMPILE_COMMANDS=ON > "$WORK/configure.log" 2>&1 || {
    echo "probe_link: configure failed; see $WORK/configure.log" >&2
    tail -20 "$WORK/configure.log" >&2
    exit 1
  }

cmake --build "$WORK/out" --parallel 8 > "$WORK/build.log" 2>&1 || {
  echo "probe_link: build failed; see $WORK/build.log" >&2
  tail -30 "$WORK/build.log" >&2
  exit 1
}

QT_QPA_PLATFORM=offscreen "$WORK/out/probe"
