cmake_minimum_required(VERSION 3.25)
if(APPLE)
  # Homebrew Qt bottles need this macOS version or newer. Keep in step with conan/macos.profile.
  set(CMAKE_OSX_DEPLOYMENT_TARGET "15.0" CACHE STRING "Minimum macOS version")
  project(tide VERSION 0.1.0 LANGUAGES CXX OBJCXX)
  set(CMAKE_OBJCXX_STANDARD 17)
  set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
else()
  project(tide VERSION 0.1.0 LANGUAGES CXX)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(TideQtPrefix)
include(TideWarnings)
include(TidePurity)
if(APPLE)
  include(TideMacBundle)
elseif(UNIX)
  include(TideLinuxInstall)
endif()

option(TIDE_FUZZ "Build libFuzzer targets (requires Homebrew LLVM)" OFF)

if(TIDE_FUZZ AND CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
  message(FATAL_ERROR
    "TIDE_FUZZ=ON needs Homebrew LLVM: Apple Clang 16 Command Line Tools ships no "
    "libclang_rt.fuzzer_osx.a. Use the `fuzz` preset, or run `brew install llvm lld`.")
endif()

# The app renders no Vulkan; skip Qt's probe for its headers.
set(CMAKE_DISABLE_FIND_PACKAGE_WrapVulkanHeaders TRUE)
find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets Network Concurrent Test)
tide_assert_qt_prefix()

find_package(SQLite3 REQUIRED)
find_package(libxml2 REQUIRED)
find_package(lexbor REQUIRED)
find_package(spdlog REQUIRED)
find_package(Catch2 REQUIRED)

# One include root for the whole tree: every layer is addressed as "storage/…", "core/…".
# Include paths do not enforce layering; the link graph below and the negative compile
# tests in tests/abi/ do.
set(TIDE_SRC "${CMAKE_CURRENT_SOURCE_DIR}/src")

# Domain types and pure helpers. No Gui, Widgets, Network or SQLite3.
add_library(tide_core STATIC
  src/core/url.cpp
  src/core/hash.cpp
  src/core/log_redact.cpp
  src/core/log.cpp
  src/core/settings_schema.cpp
  src/core/schedule_math.cpp
  src/core/date_parser.cpp
  src/core/guid.cpp
  src/core/xml_text.cpp
  src/core/xml_util.cpp
  src/core/feed_items.cpp
  src/core/feed_parser.cpp
  src/core/json_feed.cpp
  src/core/html_dom.cpp
  src/core/html_url.cpp
  src/core/html_writer.cpp
  src/core/html_walker.cpp
  src/core/html_sanitizer.cpp
  src/core/discovery_links.cpp
  src/core/reader_html.cpp
  src/core/readability_extractor.cpp
  src/core/search_query.cpp
  src/core/rule_compiler.cpp
  src/core/rule_engine.cpp
  src/core/mime_decoder.cpp
  src/core/ics_parser.cpp
  src/core/ics_recurrence.cpp
  src/core/scrape_dom.cpp
  src/core/scrape_rules.cpp
  src/core/scrape_text.cpp
)
target_include_directories(tide_core PUBLIC "${TIDE_SRC}")
tide_enable_warnings(tide_core)
target_link_libraries(tide_core
  PUBLIC Qt6::Core spdlog::spdlog
  PRIVATE LibXml2::LibXml2 lexbor::lexbor_static
)

# Platform bridge interfaces, no Objective-C++. The Q_OBJECT headers are sources so AUTOMOC
# generates their meta-object code here; a headless binary can then connect to a bridge
# signal without linking the macOS implementation.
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

if(APPLE)
  # Objective-C++ implementations of the bridge interfaces.
  add_library(tide_platform_mac STATIC
    src/platform/mac/mac_bridges.h
    src/platform/mac/speech_text.cpp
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
  set(TIDE_PLATFORM_TARGET tide_platform_mac)
elseif(UNIX)
  # Linux implementations of the bridge interfaces (Secret Service CLI, notify-send, XDG autostart,
  # spd-say/espeak-ng). Pure C++17 + Qt6::Core; no Gui/Widgets/DBus dependency.
  add_library(tide_platform_linux STATIC
    src/platform/linux/linux_bridges.h
    src/platform/mac/speech_text.cpp
    src/platform/linux/notification_bridge.cpp
    src/platform/linux/power_bridge.cpp
    src/platform/linux/keychain_bridge.cpp
    src/platform/linux/login_item_bridge.cpp
    src/platform/linux/dock_badge_bridge.cpp
    src/platform/linux/speech_bridge.cpp
  )
  tide_enable_warnings(tide_platform_linux)
  target_link_libraries(tide_platform_linux PUBLIC tide_platform_iface)
  set(TIDE_PLATFORM_TARGET tide_platform_linux)
else()
  message(FATAL_ERROR "Unsupported platform: Tide currently supports macOS and Linux.")
endif()

# The only target that includes <sqlite3.h>. resources.qrc lives here so both the app and
# tide_tests can read the migrations; storage_resources.cpp keeps the resources linked into
# consumers of this static library.
add_library(tide_storage STATIC
  src/storage/database.cpp
  src/storage/search_rank.cpp
  src/storage/migration_runner.cpp
  src/storage/statement_cache.cpp
  src/storage/schema_bootstrap.cpp
  src/storage/storage_engine.cpp
  src/storage/storage_thread.cpp
  src/storage/storage_signals.cpp
  src/storage/repositories/database_explain.cpp
  src/storage/repositories/statement.cpp
  src/storage/repositories/transaction.cpp
  src/storage/repositories/query_builder.cpp
  src/storage/repositories/feed_repository.cpp
  src/storage/repositories/article_repository.cpp
  src/storage/repositories/folder_repository.cpp
  src/storage/repositories/tag_repository.cpp
  src/storage/repositories/saved_search_repository.cpp
  src/storage/repositories/dashboard_repository.cpp
  src/storage/repositories/fetch_log_repository.cpp
  src/storage/repositories/setting_repository.cpp
  src/storage/repositories/ingest.cpp
  src/storage/repositories/rule_repository.cpp
  src/storage/repositories/rule_queries.cpp
  src/storage/repositories/article_list_repository.cpp
  src/storage/repositories/article_ai_repository.cpp
  src/storage/repositories/article_export_repository.cpp
  src/storage/repositories/library_repository.cpp
  src/storage/repositories/outbox_repository.cpp
  src/storage/repositories/publish_target_repository.cpp
  src/storage/repositories/search_index.cpp
  src/storage/repositories/sync_repository.cpp
  src/storage/backup_service.cpp
  src/storage/maintenance_service.cpp
  src/storage/storage_resources.cpp
  resources/resources.qrc
)
tide_enable_warnings(tide_storage)
target_link_libraries(tide_storage
  PUBLIC tide_core
  PRIVATE SQLite::SQLite3
)

# Owns HTTP networking. QtNetwork also reaches tide_services for local IPC.
add_library(tide_net STATIC
  src/net/fetch_worker.cpp
  src/net/http_fetcher.cpp
  src/net/imap_protocol.cpp
  src/net/imap_session.cpp
  src/net/network_thread.cpp
  src/net/per_host_tracker.cpp
  src/net/rate_limiter.cpp
  src/net/retry_after.cpp
  src/net/url_guard.cpp
  src/net/smtp_message.cpp
  src/net/smtp_session.cpp
)
tide_enable_warnings(tide_net)
target_link_libraries(tide_net PUBLIC tide_core Qt6::Network)

# Domain workflows. Never Gui or Widgets.
add_library(tide_services STATIC
  src/services/briefing_service.cpp
  src/services/dashboard_service.cpp
  src/services/favicon_service.cpp
  src/services/image_cache.cpp
  src/services/image_disk_cache.cpp
  src/services/tts_controller.cpp
  src/services/feed_finder.cpp
  src/services/fetch_scheduler.cpp
  src/services/settings_store.cpp
  src/services/retention_service.cpp
  src/services/single_instance.cpp
  src/services/navigation_router.cpp
  src/services/opml_document.cpp
  src/services/opml_service.cpp
  src/services/opml_cli.cpp
  src/services/ingest_pipeline.cpp
  src/services/content_extractor.cpp
  src/services/article_actions.cpp
  src/services/library.cpp
  src/services/rule_preview.cpp
  src/services/outbox_payload.cpp
  src/services/local_endpoint.cpp
  src/services/ai_prompts.cpp
  src/services/ai_rules.cpp
  src/services/ai_service.cpp
  src/services/sources/http_source.cpp
  src/services/sources/url_recipes.cpp
  src/services/sources/source_parser.cpp
  src/services/sources/source_adapters.cpp
  src/services/sources/source_registry.cpp
  src/services/csv_export.cpp
  src/services/notification_service.cpp
  src/services/outbox_worker.cpp
  src/services/publish_service.cpp
  src/services/sync_service.cpp
  src/services/mcp_server.cpp
  src/services/native_host.cpp
)
tide_enable_warnings(tide_services)
target_link_libraries(tide_services
  PUBLIC tide_core tide_storage tide_net tide_platform_iface Qt6::Concurrent
)

# Widgets, item models, delegates, dialogs.
add_library(tide_ui STATIC
  src/ui/app_context.h
  src/ui/article_pane.cpp
  src/ui/reader_pane.cpp
  src/ui/theme.cpp
  src/ui/ui_anchor.cpp
  src/ui/widgets/accessibility.cpp
  src/ui/widgets/app_style.cpp
  src/ui/widgets/buttons.cpp
  src/ui/widgets/icon.cpp
  src/ui/widgets/refresh_indicator.cpp
  src/ui/widgets/search_field.cpp
  src/ui/widgets/state_view.cpp
  src/ui/widgets/tab_strip.cpp
  src/ui/widgets/toast.cpp
  src/ui/list/article_row.cpp
  src/ui/list/list_catalog.cpp
  src/ui/list/thumbnail_store.cpp
  src/ui/list/article_list_model.cpp
  src/ui/list/article_delegate.cpp
  src/ui/list/article_list_view.cpp
  src/ui/list/tag_drop_shelf.cpp
  src/ui/reader/reader_document.cpp
  src/ui/reader/article_images.cpp
  src/ui/reader/article_browser.cpp
  src/ui/reader/notes_drawer.cpp
  src/ui/reader/tag_picker.cpp
  src/ui/reader/toggle_switch.cpp
  src/ui/reader/tts_bar.cpp
  src/ui/reader/ai_panel.cpp
  src/ui/rules/rule_draft.cpp
  src/ui/rules/rule_tree_editor.cpp
  src/ui/rules/rule_actions_editor.cpp
  src/ui/rules/hidden_articles_drawer.cpp
  src/ui/rules/rules_editor.cpp
  src/ui/rules/rules_window.cpp
  src/ui/sidebar/sidebar_model.cpp
  src/ui/sidebar/sidebar_delegate.cpp
  src/ui/sidebar/sidebar_dialogs.cpp
  src/ui/sidebar/sidebar_view.cpp
  src/ui/dialogs/icon_decoder_qt.cpp
  src/ui/dialogs/add_feed_dialog.cpp
  src/ui/dialogs/import_report_dialog.cpp
  src/ui/dialogs/opml_io_dialog.cpp
  src/ui/dialogs/feed_settings_dialog.cpp
  src/ui/dialogs/feed_diagnostics_dialog.cpp
  src/ui/dialogs/licenses_dialog.cpp
  src/ui/views/briefing_view.cpp
  src/ui/views/dashboard_card_dialog.cpp
  src/ui/views/dashboard_view.cpp
  src/ui/settings/form.cpp
  src/ui/settings/setting_labels.cpp
  src/ui/settings/theme_picker.cpp
  src/ui/settings/data_section.cpp
  src/ui/settings/shortcuts_section.cpp
  src/ui/settings/about_section.cpp
  src/ui/settings/advanced_sections.cpp
  src/ui/settings/settings_page.cpp
  src/ui/shell/icon_rail.cpp
  src/ui/shell/feeds_list_page.cpp
  src/ui/shell/discover_page.cpp
  src/ui/shell/main_window.cpp
)
tide_enable_warnings(tide_ui)
target_link_libraries(tide_ui PUBLIC tide_services Qt6::Widgets Qt6::Gui)

if(APPLE)
  add_executable(tide_app MACOSX_BUNDLE
    src/app/main.cpp
    src/app/app_controller.cpp
  )
else()
  add_executable(tide_app
    src/app/main.cpp
    src/app/app_controller.cpp
  )
endif()
tide_enable_warnings(tide_app)
target_link_libraries(tide_app PRIVATE tide_ui ${TIDE_PLATFORM_TARGET})
if(APPLE)
  tide_configure_macos_bundle(tide_app)
elseif(UNIX)
  tide_configure_linux_install(tide_app)
endif()

# Fail at configure time if a layer reaches a module it must not.
tide_assert_link_purity(tide_core
  FORBIDDEN Qt6::Gui Qt6::Widgets Qt6::Network SQLite::SQLite3 ${TIDE_PLATFORM_TARGET})
tide_assert_link_purity(tide_storage
  FORBIDDEN Qt6::Gui Qt6::Widgets Qt6::Network ${TIDE_PLATFORM_TARGET})
tide_assert_link_purity(tide_net
  FORBIDDEN Qt6::Gui Qt6::Widgets SQLite::SQLite3 ${TIDE_PLATFORM_TARGET})
tide_assert_link_purity(tide_platform_iface
  FORBIDDEN Qt6::Gui Qt6::Widgets Qt6::Network SQLite::SQLite3 ${TIDE_PLATFORM_TARGET})
tide_assert_link_purity(tide_services
  FORBIDDEN Qt6::Gui Qt6::Widgets SQLite::SQLite3 ${TIDE_PLATFORM_TARGET})
# The UI may link Gui/Widgets but never the database: rows reach it through repositories.
tide_assert_link_purity(tide_ui
  FORBIDDEN SQLite::SQLite3)

enable_testing()
add_subdirectory(tests)
