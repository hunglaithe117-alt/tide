# libFuzzer targets, built only with -DTIDE_FUZZ=ON. Run them with scripts/fuzz.sh.
function(tide_add_fuzzer name)
  add_executable(fuzz_${name} fuzz_${name}.cpp)
  target_link_libraries(fuzz_${name} PRIVATE ${ARGN})
  target_link_options(fuzz_${name} PRIVATE -fsanitize=fuzzer,address,undefined)
endfunction()

tide_add_fuzzer(feed_parser tide_core)
tide_add_fuzzer(html_sanitizer tide_core)
tide_add_fuzzer(opml_import tide_services)
tide_add_fuzzer(search_query tide_core SQLite::SQLite3)
