# Every UI test registered through this helper runs headless without an ad-hoc env prefix.
function(tide_add_ui_test name)
  add_test(NAME ${name} COMMAND ${ARGN})
  set_tests_properties(${name} PROPERTIES
    LABELS "ui"
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
  )
endfunction()

# Headless unit and integration tests. No Qt6::Widgets or Qt6::Gui.
add_executable(tide_tests
  support/test_main.cpp
  support/local_http_fixture.cpp
  unit/test_url_guard.cpp
  unit/test_rate_limiter.cpp
  integration/test_http_fetcher.cpp
  integration/test_scheduler.cpp
  integration/test_feed_finder.cpp
  integration/test_favicon.cpp
  integration/test_briefing.cpp
  integration/test_dashboard.cpp
  integration/test_image_cache.cpp
  unit/test_tts_controller.cpp
  unit/test_link_graph.cpp
  unit/test_url_key.cpp
  unit/test_duplicate_hash.cpp
  unit/test_redact.cpp
  unit/test_settings_schema.cpp
  unit/test_schedule_math.cpp
  unit/test_date_parser.cpp
  unit/test_guid.cpp
  unit/test_json_feed.cpp
  unit/test_feed_parser.cpp
  unit/test_opml_document.cpp
  integration/test_opml_import.cpp
  integration/test_opml_export.cpp
  unit/test_html_sanitizer.cpp
  unit/test_discovery_links.cpp
  unit/test_reader_html.cpp
  unit/test_readability.cpp
  unit/test_search_query.cpp
  integration/test_search_query_fts.cpp
  unit/test_rule_engine.cpp
  unit/test_rule_compile.cpp
  unit/test_rule_safety.cpp
  unit/test_imap_protocol.cpp
  unit/test_mime_decoder.cpp
  integration/test_imap_session.cpp
  support/local_imap_fixture.cpp
  integration/test_migration.cpp
  integration/test_pragmas.cpp
  integration/test_two_lane.cpp
  integration/test_shutdown.cpp
  integration/test_cancel.cpp
  integration/test_ingest.cpp
  integration/test_cascade.cpp
  integration/test_keyset.cpp
  integration/test_queries.cpp
  integration/test_markread.cpp
  integration/test_markread_scope.cpp
  integration/test_settings_store.cpp
  integration/test_retention.cpp
  integration/test_fetch_log_prune.cpp
  integration/test_backup.cpp
  unit/test_log_redaction.cpp
  unit/test_log_rotation.cpp
  integration/test_single_instance.cpp
  integration/test_native_host.cpp
  unit/test_bridge_moc.cpp
  unit/test_sources_and_formats.cpp
  integration/test_phase7_services.cpp
  integration/test_ingest_pipeline.cpp
  integration/test_extraction.cpp
  integration/test_duplicates.cpp
  integration/test_csv_export.cpp
  integration/test_ai_rules.cpp
  integration/test_adapter_mastodon.cpp
  integration/test_adapter_gnews.cpp
  integration/test_outbox.cpp
  integration/test_publish.cpp
  integration/test_sync_backend.cpp
  integration/test_audit_services.cpp
  integration/test_svc_gaps.cpp
  integration/test_fetch_memory.cpp
  integration/test_image_cache_order.cpp
  integration/test_notification_rules.cpp
  integration/test_extraction_order.cpp
  integration/test_duplicate_marking.cpp
  integration/test_adapter_youtube.cpp
  integration/test_adapter_pages.cpp
  integration/test_imap_adapter.cpp
  integration/test_publish_interrupted.cpp
  integration/test_ai_service.cpp
  integration/test_live_settings.cpp
  integration/test_ingest_acceptance.cpp
  unit/test_ui_strings.cpp
)
tide_enable_warnings(tide_tests)
# Some tests read first-party sources.
target_compile_definitions(tide_tests PRIVATE TIDE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
# Some tests launch the app. Naming its path in a definition is not a build edge (CMP0112),
# so the dependency is stated explicitly.
target_compile_definitions(tide_tests PRIVATE TIDE_APP_PATH="$<TARGET_FILE:tide_app>")
add_dependencies(tide_tests tide_app)
# Qt6::Test (for QSignalSpy) depends only on Core, so the binary stays headless.
target_link_libraries(tide_tests PRIVATE tide_services Catch2::Catch2 Qt6::Test)
target_include_directories(tide_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
tide_assert_link_purity(tide_tests FORBIDDEN Qt6::Gui Qt6::Widgets SQLite::SQLite3)

# One ctest entry per Catch2 tag. Every test case in tide_tests needs a tag listed here,
# otherwise ctest does not run it.
function(tide_add_suites label)
  foreach(suite IN LISTS ARGN)
    add_test(NAME ${suite} COMMAND tide_tests "[${suite}]")
    set_tests_properties(${suite} PROPERTIES LABELS "${label}")
  endforeach()
endfunction()

tide_add_suites(unit
  link_graph url_key duplicate_hash redact settings_schema schedule_math bridge_moc
  log_redaction log_rotation url_guard rate_limiter)
tide_add_suites(unit rule_engine rule_compile rule_safety imap_protocol mime_decoder)
tide_add_suites(integration imap_session)
tide_add_suites(unit
  html_sanitizer discovery_links reader_html readability search_query)
tide_add_suites(integration search_query_fts)
tide_add_suites(integration
  migration pragmas two_lane shutdown cancel ingest cascade keyset queries markread
  markread_scope settings_store retention fetch_log_prune backup single_instance native_host
  fetch_streaming fetch_timeout fetch_gzip redirects http_scenarios lane_isolation
  scheduler_transitions scheduler_wake opml_pacing feed_finder favicon)

tide_add_suites(integration image_cache tts_controller)
tide_add_suites(unit date_parser guid json_feed feed_parser opml_document)
tide_add_suites(integration opml_import opml_export)
tide_add_suites(integration briefing dashboard)
tide_add_suites(unit sources_and_formats)
tide_add_suites(integration phase7_services)
tide_add_suites(integration
  ingest_pipeline extraction duplicates csv_export ai_rules adapter_mastodon adapter_gnews)
tide_add_suites(integration audit_services)
tide_add_suites(integration svc_gaps)

tide_add_suites(integration outbox publish sync_backend)
tide_add_suites(integration notification_rules adapter_youtube adapter_bluesky adapter_telegram
  adapter_scrape imap_adapter ai_service live_settings)
tide_add_suites(integration ingest_acceptance)
tide_add_suites(unit ui_strings)

# The first migration must stay identical to docs/schema.sql.
add_test(NAME schema_matches_docs
  COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/verify_schema.sh")
set_tests_properties(schema_matches_docs PROPERTIES LABELS "schema")

# Widget tests, offscreen.
add_executable(tide_ui_tests
  ui/ui_harness_test.cpp
)
tide_enable_warnings(tide_ui_tests)
# tide_ui already propagates tide_platform_iface; linking it again would duplicate the archive.
target_link_libraries(tide_ui_tests PRIVATE tide_ui Qt6::Test)

tide_add_ui_test(ui_harness tide_ui_tests)

# Window, navigation, folder, tag and subscription tests, offscreen.
add_executable(tide_shell_tests
  support/ui_test_main.cpp
  ui/test_widgets.cpp
  ui/test_shell_and_panes.cpp
  ui/test_sidebar_model.cpp
  ui/test_rules_editor.cpp
  ui/test_dialogs_and_views.cpp
  ui/test_article_model.cpp
  ui/test_article_delegate.cpp
  ui/test_tts_bar.cpp
  ui/test_tag_picker.cpp
  ui/test_feeds_list_page.cpp
  ui/test_accessibility.cpp
  ui/test_settings_blank.cpp
  ui/test_settings_outbound.cpp
  ui/test_audit_ui.cpp
  ui/test_svc_gaps_ui.cpp
  ui/test_library_management.cpp
  ui/test_view_states.cpp
  ui/test_library_counts.cpp
  ui/test_list_performance.cpp
  ui/test_reader_view.cpp
  ui/test_subscribe_flow.cpp
  ui/test_m1_gate.cpp
  ui/test_search_acceptance.cpp
  ui/test_sticky_headers.cpp
  ui/test_criteria_ui.cpp
  support/local_http_fixture.cpp
)
tide_enable_warnings(tide_shell_tests)
target_link_libraries(tide_shell_tests PRIVATE tide_ui Catch2::Catch2 Qt6::Test)
target_include_directories(tide_shell_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
foreach(suite IN ITEMS ui_widgets ui_shell sidebar_model rules_editor dialogs_and_views
                       article_model article_delegate tts_bar tag feeds_list accessibility
                       settings_blank audit_ui)
  tide_add_ui_test(${suite} tide_shell_tests "[${suite}]")
endforeach()
# These time frames and loads, so no other suite runs beside them.
set_tests_properties(article_delegate article_model feeds_list sidebar_model PROPERTIES
  RUN_SERIAL TRUE)

# The composition root itself, offscreen and with fake Keychain and notification bridges.
add_executable(tide_app_tests
  support/ui_test_main.cpp
  ui/test_app_controller.cpp
  ui/test_app_settings.cpp
  ${PROJECT_SOURCE_DIR}/src/app/app_controller.cpp
)
tide_enable_warnings(tide_app_tests)
target_link_libraries(tide_app_tests PRIVATE tide_ui ${TIDE_PLATFORM_TARGET} Catch2::Catch2 Qt6::Test)
target_include_directories(tide_app_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
tide_add_ui_test(app_controller tide_app_tests "[app_controller]")
tide_add_ui_test(app_settings tide_app_tests "[app_settings]")

tide_add_ui_test(settings_outbound tide_shell_tests "[settings_outbound]")
tide_add_ui_test(svc_gaps_ui tide_shell_tests "[svc_gaps_ui]")
tide_add_ui_test(criteria_ui tide_shell_tests "[criteria_ui]")
tide_add_ui_test(library_management tide_shell_tests "[library_management]")
foreach(suite IN ITEMS reader_view subscribe_flow read_undo search_acceptance sticky_headers)
  tide_add_ui_test(${suite} tide_shell_tests "[${suite}]")
endforeach()

if(APPLE)
  # macOS bridge tests, run outside an app bundle. Silent and free of side effects.
  add_executable(tide_platform_mac_tests
    support/test_main.cpp
    platform/test_speech_text.cpp
    platform/test_speech_bridge.mm
    platform/test_power_bridge.mm
    platform/test_notification_bridge.mm
    platform/test_system_bridges.mm
  )
  tide_enable_warnings(tide_platform_mac_tests)
  target_compile_options(tide_platform_mac_tests PRIVATE
    "$<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>")
  target_link_libraries(tide_platform_mac_tests PRIVATE
    tide_platform_mac Catch2::Catch2 Qt6::Test)

  add_test(NAME platform_mac COMMAND tide_platform_mac_tests)
  set_tests_properties(platform_mac PROPERTIES LABELS "platform" TIMEOUT 120)

  # Visible and audible bridge checks, built and run only by hand.
  add_executable(tide_platform_mac_manual EXCLUDE_FROM_ALL MACOSX_BUNDLE
    platform/manual_mac_checks.mm
  )
  tide_enable_warnings(tide_platform_mac_manual)
  target_compile_options(tide_platform_mac_manual PRIVATE
    "$<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>")
  target_link_libraries(tide_platform_mac_manual PRIVATE tide_platform_mac Qt6::Gui)
  set_target_properties(tide_platform_mac_manual PROPERTIES
    MACOSX_BUNDLE_GUI_IDENTIFIER "app.tide.reader.manualcheck"
    MACOSX_BUNDLE_BUNDLE_NAME "Tide bridge checks")
elseif(UNIX)
  # Pure speech text splitter tests on Linux.
  add_executable(tide_platform_linux_tests
    support/test_main.cpp
    platform/test_speech_text.cpp
  )
  tide_enable_warnings(tide_platform_linux_tests)
  target_link_libraries(tide_platform_linux_tests PRIVATE
    tide_platform_linux Catch2::Catch2 Qt6::Test)
  add_test(NAME platform_linux COMMAND tide_platform_linux_tests)
  set_tests_properties(platform_linux PROPERTIES LABELS "platform" TIMEOUT 60)
endif()

# Benchmark harness. Only Release timings are meaningful.
add_executable(tide_bench
  bench/generator.cpp
  bench/tide_bench.cpp
)
tide_enable_warnings(tide_bench)
target_include_directories(tide_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(tide_bench PRIVATE tide_ui Qt6::Concurrent)
# Checks that the harness works; a debug build says nothing about the budgets.
add_test(NAME bench_quick COMMAND tide_bench --feeds 500 --articles 10000 --report-only)
# Longer under a sanitizer, and it writes a few hundred MB.
set_tests_properties(bench_quick PROPERTIES
  LABELS "bench" ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 600)

# Purity gate: the allowed dependencies link; a forbidden include must fail.
add_executable(purity_happy
  abi/purity_happy.cpp
)
tide_enable_warnings(purity_happy)
# libxml2 and lexbor are PRIVATE to tide_core, so a consumer names them itself; the point of
# this TU is that all four libraries coexist in one binary without Qt6::Gui.
target_link_libraries(purity_happy PRIVATE tide_core LibXml2::LibXml2 lexbor::lexbor_static)

add_test(NAME purity_happy COMMAND purity_happy)
set_tests_properties(purity_happy PROPERTIES LABELS "purity")

# Negative targets are built on demand by the tests below, never by the default build.
add_subdirectory(abi/negative EXCLUDE_FROM_ALL)

foreach(layer IN ITEMS core services)
  add_test(NAME layer_purity_${layer}_negative
    COMMAND ${CMAKE_COMMAND}
      -DBUILD_DIR=${CMAKE_BINARY_DIR}
      -DTARGET=tide_purity_negative_${layer}
      "-DEXPECTED=QImage.*(file not found|No such file or directory)"
      -P ${CMAKE_CURRENT_SOURCE_DIR}/abi/purity_negative.cmake)
  set_tests_properties(layer_purity_${layer}_negative PROPERTIES
    LABELS "purity"
    # Both cases drive the same build tree, which is not safe to do concurrently.
    RUN_SERIAL TRUE
  )
endforeach()

# Startup contract of the app executable (--smoke).
add_test(
  NAME bundle_smoke
  COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/run_smoke.sh" "$<TARGET_FILE:tide_app>"
)
set_tests_properties(bundle_smoke PROPERTIES LABELS "bundle" TIMEOUT 30)

if(TIDE_FUZZ)
  add_subdirectory(fuzz)
endif()
