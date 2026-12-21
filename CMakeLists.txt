cmake_minimum_required(VERSION 3.25)
project(tide VERSION 0.1.0 LANGUAGES CXX OBJCXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_OBJCXX_STANDARD 17)
set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(TideQtPrefix)
include(TideWarnings)
include(TidePurity)
include(TideMacBundle)

option(TIDE_FUZZ "Build libFuzzer targets (requires Homebrew LLVM, D-011)" OFF)

if(TIDE_FUZZ AND CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
  message(FATAL_ERROR
    "TIDE_FUZZ=ON needs Homebrew LLVM: Apple Clang 16 Command Line Tools ships no "
    "libclang_rt.fuzzer_osx.a (D-011). Use the `fuzz` preset, or run `brew install llvm lld`.")
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets Network Concurrent Test)
tide_assert_qt_prefix()

find_package(SQLite3 REQUIRED)
find_package(libxml2 REQUIRED)
find_package(lexbor REQUIRED)
find_package(spdlog REQUIRED)
find_package(Catch2 REQUIRED)

# One include root for the whole tree: every layer is addressed as "storage/…", "core/…".
# Layering is not enforced by include paths — it is enforced by the link graph below and by
# the negative compile tests in tests/abi/, because a forbidden include only fails when the
# header it needs is absent from the target's link interface (01 §2).
set(TIDE_SRC "${CMAKE_CURRENT_SOURCE_DIR}/src")

# --- tide_core: domain types, pure helpers. No Gui, no Widgets, no Network, no SQLite3. ------
add_library(tide_core STATIC
  src/core/url.cpp
  src/core/hash.cpp
  src/core/log_redact.cpp
  src/core/log.cpp
  src/core/settings_schema.cpp
  src/core/schedule_math.cpp
)
target_include_directories(tide_core PUBLIC "${TIDE_SRC}")
tide_enable_warnings(tide_core)
target_link_libraries(tide_core
  PUBLIC Qt6::Core spdlog::spdlog
  PRIVATE LibXml2::LibXml2 lexbor::lexbor_static
)

# --- tide_platform_iface: the six bridge interfaces. Zero Objective-C++. -------------------
# The three Q_OBJECT headers are sources so AUTOMOC emits their meta-object code here, once,
# for every consumer: a headless binary can connect to a bridge signal without linking the
# Objective-C++ implementation (T2.5).
add_library(tide_platform_iface STATIC
  src/platform/interfaces/dock_badge_bridge.h
  src/platform/interfaces/keychain_bridge.h
  src/platform/interfaces/login_item_bridge.h
  src/platform/interfaces/notification_bridge.h
  src/platform/interfaces/power_bridge.h
  src/platform/interfaces/speech_bridge.h
)
target_include_directories(tide_platform_iface PUBLIC "${TIDE_SRC}")
target_link_libraries(tide_platform_iface PUBLIC tide_core)

# --- tide_platform_mac: Objective-C++ implementations (T5.6a/T6.6b) behind those headers. ----
add_library(tide_platform_mac STATIC
  src/platform/mac/mac_bridges.h
  src/platform/mac/notification_bridge.mm
  src/platform/mac/power_bridge.mm
  src/platform/mac/keychain_bridge.mm
  src/platform/mac/login_item_bridge.mm
  src/platform/mac/dock_badge_bridge.mm
  src/platform/mac/speech_bridge.mm
)
tide_enable_warnings(tide_platform_mac)
target_link_libraries(tide_platform_mac PUBLIC tide_platform_iface)
target_compile_options(tide_platform_mac PRIVATE
  "$<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>"
)
target_link_libraries(tide_platform_mac PRIVATE
  "-framework UserNotifications"
  "-framework Security"
  "-framework ServiceManagement"
  "-framework AppKit"
  "-framework AVFoundation"
  "-framework CoreGraphics"
)

# --- tide_storage: the only target that includes <sqlite3.h>. -------------------------------
# resources.qrc rides here rather than on tide_app so both the app and tide_tests can read
# :/migrations/001_init.sql; storage_resources.cpp is the anchor that keeps the bundle linked
# into a static-library consumer (T1.3 correction 1).
add_library(tide_storage STATIC
  src/storage/database.cpp
  src/storage/migration_runner.cpp
  src/storage/statement_cache.cpp
  src/storage/schema_bootstrap.cpp
  src/storage/storage_engine.cpp
  src/storage/storage_thread.cpp
  src/storage/storage_signals.cpp
  # T1.5 — the SQL contract: one repository per table, the article query builder, the ingest
  # transaction, and Database::explain (which lives here so it binds through Statement).
  src/storage/repositories/database_explain.cpp
  src/storage/repositories/statement.cpp
  src/storage/repositories/transaction.cpp
  src/storage/repositories/query_builder.cpp
  src/storage/repositories/feed_repository.cpp
  src/storage/repositories/article_repository.cpp
  src/storage/repositories/folder_repository.cpp
  src/storage/repositories/tag_repository.cpp
  src/storage/repositories/saved_search_repository.cpp
  src/storage/repositories/fetch_log_repository.cpp
  src/storage/repositories/setting_repository.cpp
  src/storage/repositories/ingest.cpp
  # T1.6 — the bounded online backup (with its own Q_OBJECT signals) and the nightly sequence.
  src/storage/backup_service.cpp
  src/storage/backup_service.h
  src/storage/maintenance_service.cpp
  # Q_OBJECT: listed so AUTOMOC owns the meta-object build for the storage thread's signals.
  src/storage/storage_signals.h
  src/storage/storage_resources.cpp
  resources/resources.qrc
)
tide_enable_warnings(tide_storage)
target_link_libraries(tide_storage
  PUBLIC tide_core
  PRIVATE SQLite::SQLite3
)

# --- tide_net: the only target that includes Qt6::Network. ----------------------------------
add_library(tide_net STATIC
  src/net/net_anchor.cpp
)
tide_enable_warnings(tide_net)
target_link_libraries(tide_net PUBLIC tide_core Qt6::Network)

# --- tide_services: domain workflows. Never Gui, never Widgets (D-004). ---------------------
add_library(tide_services STATIC
  # T1.5 — live settings over SettingRepository + SettingsSchema (05 §7.2). Qt6::Core only.
  src/services/settings_store.cpp
  src/services/settings_store.h
  # T1.6 — per-feed and global retention in Background batches (02 §6.1).
  src/services/retention_service.cpp
  src/services/retention_service.h
  # T1.7 — the single-instance lock and IPC hand-off (01 §7), plus the deep-link seam phase 4
  # fills in. Qt6::Core plus the QLocalServer/QtNetwork that tide_net already propagates.
  src/services/single_instance.cpp
  src/services/single_instance.h
  src/services/navigation_router.cpp
  src/services/navigation_router.h
)
tide_enable_warnings(tide_services)
target_link_libraries(tide_services
  PUBLIC tide_core tide_storage tide_net tide_platform_iface Qt6::Concurrent
)

# --- tide_ui: widgets, item models, delegates, dialogs. -------------------------------------
add_library(tide_ui STATIC
  src/ui/ui_anchor.cpp
)
tide_enable_warnings(tide_ui)
target_link_libraries(tide_ui PUBLIC tide_services Qt6::Widgets Qt6::Gui)

# --- tide_app: entry point, AppController. Resources live in tide_storage (T1.3). -----------
add_executable(tide_app MACOSX_BUNDLE
  src/app/main.cpp
)
tide_enable_warnings(tide_app)
target_link_libraries(tide_app PRIVATE tide_ui tide_platform_mac)
tide_configure_macos_bundle(tide_app)

# Configure-time half of the purity gate: the shipped graph cannot reform the edges below.
tide_assert_link_purity(tide_core
  FORBIDDEN Qt6::Gui Qt6::Widgets Qt6::Network SQLite::SQLite3 tide_platform_mac)
tide_assert_link_purity(tide_storage
  FORBIDDEN Qt6::Gui Qt6::Widgets Qt6::Network tide_platform_mac)
tide_assert_link_purity(tide_net
  FORBIDDEN Qt6::Gui Qt6::Widgets SQLite::SQLite3 tide_platform_mac)
tide_assert_link_purity(tide_platform_iface
  FORBIDDEN Qt6::Gui Qt6::Widgets Qt6::Network SQLite::SQLite3 tide_platform_mac)
tide_assert_link_purity(tide_services
  FORBIDDEN Qt6::Gui Qt6::Widgets SQLite::SQLite3 tide_platform_mac)
# The UI may link Gui/Widgets but never the database: rows reach it through repositories.
tide_assert_link_purity(tide_ui
  FORBIDDEN SQLite::SQLite3)

enable_testing()
add_subdirectory(tests)
