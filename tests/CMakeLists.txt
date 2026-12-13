# Test tree (01 §2 rows for tide_tests, tide_ui_tests, tide_platform_mac_tests, tide_bench).
#
# Phase 1 establishes the harness: the headless UI environment, the purity gate and the bundle
# smoke test. Later phases only add test cases to these targets.

# Every UI test registered through this helper runs headless without an ad-hoc env prefix.
function(tide_add_ui_test name)
  add_test(NAME ${name} COMMAND ${ARGN})
  set_tests_properties(${name} PROPERTIES
    LABELS "ui"
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
  )
endfunction()

# --- headless unit + integration tests. No Qt6::Widgets, no Qt6::Gui. -----------------------
add_executable(tide_tests
  unit/test_link_graph.cpp
  unit/test_url_key.cpp
  unit/test_duplicate_hash.cpp
  unit/test_redact.cpp
  unit/test_settings_schema.cpp
  unit/test_schedule_math.cpp
  integration/test_migration.cpp
  integration/test_pragmas.cpp
  integration/test_two_lane.cpp
  integration/test_shutdown.cpp
  integration/test_cancel.cpp
  # T1.5 — 08 §4 tests 2, 3 and 4, the golden EXPLAIN plans, mark-read/undo and live settings.
  integration/test_ingest.cpp
  integration/test_cascade.cpp
  integration/test_keyset.cpp
  integration/test_queries.cpp
  integration/test_markread.cpp
  integration/test_markread_scope.cpp
  integration/test_settings_store.cpp
  # T1.6 — 08 §4 tests 6 and 7: retention protection/D-014, fetch_log pruning, bounded backup.
  integration/test_retention.cpp
  integration/test_fetch_log_prune.cpp
  integration/test_backup.cpp
  # T1.7 — 01 §6 logging redaction (plus the source lint) and 01 §7 single-instance IPC.
  unit/test_log_redaction.cpp
  # T1.7 verification e — the rotating sink's file set and the state shutdown() leaves.
  unit/test_log_rotation.cpp
  integration/test_single_instance.cpp
  # T2.5 — the Q_OBJECT bridge meta-object code lives in tide_platform_iface, so a headless
  # TU can connect to IPowerAndActivityBridge::willSleep without linking tide_platform_mac.
  unit/test_bridge_moc.cpp
)
tide_enable_warnings(tide_tests)
# The redaction lint and the startup-order assertion read first-party sources.
target_compile_definitions(tide_tests PRIVATE TIDE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
# The 01 §4.2/§6 sink cases launch the shipped executable in a sandboxed HOME. Naming the path
# in a compile definition is not a build edge on its own (CMP0112), so the dependency is stated.
target_compile_definitions(tide_tests PRIVATE TIDE_APP_PATH="$<TARGET_FILE:tide_app>")
add_dependencies(tide_tests tide_app)
# Qt6::Test supplies QSignalSpy for the storage-thread signal tests; it is a Core-only module,
# so the headless purity gate below still holds.
target_link_libraries(tide_tests PRIVATE tide_services Catch2::Catch2WithMain Qt6::Test)
tide_assert_link_purity(tide_tests FORBIDDEN Qt6::Gui Qt6::Widgets SQLite::SQLite3)

add_test(NAME unit COMMAND tide_tests)
set_tests_properties(unit PROPERTIES LABELS "unit")

# Per-suite entries (T1.2) so one algorithm can be verified without the whole headless suite:
# each runs the Catch2 tag that the suite's cases carry.
foreach(suite IN ITEMS url_key duplicate_hash redact settings_schema schedule_math bridge_moc)
  add_test(NAME ${suite} COMMAND $<TARGET_FILE:tide_tests> "[${suite}]")
  set_tests_properties(${suite} PROPERTIES LABELS "unit")
endforeach()

# Storage protocol entries (T1.3) and the two-lane engine (T1.4): the migration runner, the
# pragma/statement lifecycle, lane priority, delta coalescing and shutdown. They reach the
# database through the engine, never through <sqlite3.h> (T1.3 correction 2).
foreach(suite IN ITEMS migration pragmas two_lane shutdown cancel)
  add_test(NAME ${suite} COMMAND $<TARGET_FILE:tide_tests> "[${suite}]")
  set_tests_properties(${suite} PROPERTIES LABELS "integration")
endforeach()

# The T1.5 SQL contract: idempotent ingest (08 §4 test 2), the feed cascade delete (test 3),
# keyset paging under writes (test 4), the golden EXPLAIN plans, mark-read/undo, and live
# settings. T1.6 adds retention (test 6), fetch_log pruning and the bounded backup (test 7).
foreach(suite IN ITEMS ingest cascade keyset queries markread markread_scope
                      settings_store retention fetch_log_prune backup)
  add_test(NAME ${suite} COMMAND $<TARGET_FILE:tide_tests> "[${suite}]")
  set_tests_properties(${suite} PROPERTIES LABELS "integration")
endforeach()

# T1.7 — the URL redaction helper and its source lint (01 §6), and the single-instance lock,
# socket naming and IPC round trip (01 §7).
add_test(NAME log_redaction COMMAND $<TARGET_FILE:tide_tests> "[log_redaction]")
set_tests_properties(log_redaction PROPERTIES LABELS "unit")
# T1.7 verification e — 5 MB × 3 rotation and the re-init rule, through the real sinks.
add_test(NAME log_rotation COMMAND $<TARGET_FILE:tide_tests> "[log_rotation]")
set_tests_properties(log_rotation PROPERTIES LABELS "unit")
add_test(NAME single_instance COMMAND $<TARGET_FILE:tide_tests> "[single_instance]")
set_tests_properties(single_instance PROPERTIES LABELS "integration")

# docs/schema.sql is the source of truth for resources/migrations/001_init.sql (T0.3). The
# migration kept its equality claim, so the suite checks it instead of a duplicate build step
# (T1.3 correction 7).
add_test(NAME schema_matches_docs
  COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/verify_schema.sh")
set_tests_properties(schema_matches_docs PROPERTIES LABELS "schema")

# --- widget tests, mock platform bridges, offscreen. ---------------------------------------
add_executable(tide_ui_tests
  ui/ui_harness_test.cpp
)
tide_enable_warnings(tide_ui_tests)
# tide_ui propagates tide_platform_iface (and its bridge meta-objects); linking it again would
# put the same static archive on the link line twice.
target_link_libraries(tide_ui_tests PRIVATE tide_ui Qt6::Test)

tide_add_ui_test(ui_harness tide_ui_tests)

# --- unbundled macOS bridge tests (T5.6a's nil-bundle guard runs here). ---------------------
add_executable(tide_platform_mac_tests
  platform/test_mac_bridge_stub.cpp
)
tide_enable_warnings(tide_platform_mac_tests)
target_link_libraries(tide_platform_mac_tests PRIVATE tide_platform_mac Catch2::Catch2WithMain)

add_test(NAME platform_mac_stub COMMAND tide_platform_mac_tests)
set_tests_properties(platform_mac_stub PROPERTIES LABELS "platform")

# --- benchmark harness. Timings are evidence only from conan-release (T5.7). ---------------
add_executable(tide_bench
  bench/bench_stub.cpp
)
tide_enable_warnings(tide_bench)
target_link_libraries(tide_bench PRIVATE tide_ui Catch2::Catch2WithMain)

# --- purity gate: happy path links, forbidden include must fail. ---------------------------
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
      "-DEXPECTED=QImage' file not found"
      -P ${CMAKE_CURRENT_SOURCE_DIR}/abi/purity_negative.cmake)
  set_tests_properties(layer_purity_${layer}_negative PROPERTIES
    LABELS "purity"
    # Both cases drive the same build tree; Make does not lock it.
    RUN_SERIAL TRUE
  )
endforeach()

# --- shipped-binary startup contract (01 §4.2). --------------------------------------------
add_test(
  NAME bundle_smoke
  COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/run_smoke.sh" "$<TARGET_FILE:tide_app>"
)
set_tests_properties(bundle_smoke PROPERTIES LABELS "bundle" TIMEOUT 30)
